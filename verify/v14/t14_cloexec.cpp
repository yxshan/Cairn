/* ★ t14（verifier）独立探针：G5 —— `FD_CLOEXEC` 的**兑现**与**失败路径不关**。
 *
 * 三格，全部用行为判定（不引用 t13 的叙述）：
 *   A. 置 `FD_CLOEXEC` 后 execve `/bin/cloexec` ⇒ **被 exec 出来的新映像**检查 fd 9：
 *      必须 `-EBADF`（子进程 exit 0，日志里是 `cloexec: OK …`）。
 *   B. **判别力对照**：同样 execve `/bin/cloexec`，但不置 `FD_CLOEXEC` ⇒ 新映像必须看到
 *      fd 9 **仍然存在**（子进程 exit 1，日志里是 `cloexec: FAIL …`）。
 *      ⇒ 若 A、B 的结论相同，说明 `/bin/cloexec` 的判据是硬编码的，A 不能算证据。
 *   C. **失败路径不关**：在**本进程**置 `FD_CLOEXEC` 之后 execve 一个不存在的路径
 *      （必然失败、返回 -ENOENT）⇒ fd 9 必须**原样还在**（`F_GETFD` 仍带 CLOEXEC、还能读）。
 *      Linux 也是这么定义的：失败的 execve 不动 fd 表。
 * ⚠️ 用户程序不能有 .bss。 */

#include "probe.hpp"

using namespace v14v;

namespace {

inline constexpr u64 Fd_cloexec_target = 9;

/* 把 `/hello.txt` 接到 fd 9（dup3 精确指定目标号）。返回 9 或负 errno。 */
[[nodiscard]] i64 put_file_on_fd9() noexcept
{
    const i64 f = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                            reinterpret_cast<u64>("/hello.txt"), 0, 0);
    if (f < 3) { return f; }
    const i64 d = usr::sys3(usr::Nr_dup3, static_cast<u64>(f), Fd_cloexec_target, 0);
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(f));
    return d;
}

/* 跑一次 `/bin/cloexec`，返回它的退出码。 */
[[nodiscard]] i64 run_cloexec() noexcept
{
    const i64 kid = usr::sys0(usr::Nr_clone);
    if (kid == 0) {
        char p[14] = { '/', 'b', 'i', 'n', '/', 'c', 'l', 'o', 'e', 'x', 'e', 'c', 0, 0 };
        char a0[9] = { 'c', 'l', 'o', 'e', 'x', 'e', 'c', 0, 0 };
        char* av[2] = { a0, 0 };
        (void)usr::sys4(usr::Nr_execve, reinterpret_cast<u64>(p),
                        reinterpret_cast<u64>(av), 0, 0);
        es("V14V: child execve /bin/cloexec FAILED\n");
        (void)usr::sys1(usr::Nr_exit_group, 253);
        for (;;) { }
    }
    u64 st = 0;
    (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid), reinterpret_cast<u64>(&st), 0, 0);
    return static_cast<i64>((st >> 8) & 0xFF);
}

} // namespace

extern "C" void _start(long argc, char** argv) noexcept
{
    (void)argc;
    (void)argv;
    begin("探针 T14-CLOEXEC：FD_CLOEXEC 的兑现 / 对照 / 失败路径");

    /* ---- A：置 CLOEXEC ⇒ 新映像必须看到 fd 9 已关闭 ---- */
    const i64 a_fd = put_file_on_fd9();
    mark("A 前提：/hello.txt 接在 fd 9 上", a_fd == 9, a_fd);
    if (a_fd == 9) {
        const i64 s = usr::sys3(usr::Nr_fcntl, Fd_cloexec_target, 2 /*F_SETFD*/, 1 /*FD_CLOEXEC*/);
        mark("A 前提：fcntl(9, F_SETFD, FD_CLOEXEC) == 0", s == 0, s);
        mark("A 前提：fcntl(9, F_GETFD) == 1", usr::sys3(usr::Nr_fcntl,
             Fd_cloexec_target, 1, 0) == 1, 0);
        const i64 rc = run_cloexec();
        mark("A：execve 成功后新映像看到 fd 9 已关闭（子进程 exit 0）", rc == 0, rc);
    }

    /* ---- B：判别力对照 —— 不置 CLOEXEC ⇒ 新映像必须看到 fd 9 还在 ---- */
    const i64 b_fd = put_file_on_fd9();          // 复用同一个号（dup3 会先关掉旧的）
    mark("B 前提：/hello.txt 又接回 fd 9", b_fd == 9, b_fd);
    if (b_fd == 9) {
        (void)usr::sys3(usr::Nr_fcntl, Fd_cloexec_target, 2 /*F_SETFD*/, 0);
        mark("B 前提：F_GETFD == 0（没有 CLOEXEC）",
             usr::sys3(usr::Nr_fcntl, Fd_cloexec_target, 1, 0) == 0, 0);
        const i64 rc = run_cloexec();
        mark("B 对照：没有 CLOEXEC 时新映像**看到 fd 9 还在**（子进程 exit 1）"
             " ⇒ 判据不是硬编码", rc == 1, rc);
    }

    /* ---- C：本来进程内 execve 失败 ⇒ 不许关任何 fd ---- */
    const i64 c_fd = put_file_on_fd9();
    mark("C 前提：fd 9 就位", c_fd == 9, c_fd);
    if (c_fd == 9) {
        (void)usr::sys3(usr::Nr_fcntl, Fd_cloexec_target, 2 /*F_SETFD*/, 1);
        char bad[20] = { '/', 'n', 'o', '-', 's', 'u', 'c', 'h', '-', 'f', 'i', 'l', 'e', 0 };
        const i64 e = usr::sys4(usr::Nr_execve, reinterpret_cast<u64>(bad), 0, 0, 0);
        mark("C 前提：execve(不存在的路径) == -ENOENT（失败）", e == -2, e);
        mark("C：失败的 execve 之后 fd 9 仍然带着 CLOEXEC（F_GETFD == 1）",
             usr::sys3(usr::Nr_fcntl, Fd_cloexec_target, 1, 0) == 1, 0);
        char b[4] = {};
        const i64 r = usr::sys3(usr::Nr_read, Fd_cloexec_target, reinterpret_cast<u64>(b), 4);
        mark("C：失败的 execve 之后 fd 9 仍然可读（读到 4 字节）", r == 4, r);
        (void)usr::sys1(usr::Nr_close, Fd_cloexec_target);
    }

    /* 给引导的 V10 门禁一个 fork */
    {
        const i64 kid = usr::sys0(usr::Nr_clone);
        if (kid == 0) { (void)usr::sys1(usr::Nr_exit, 0); for (;;) { } }
        u64 st = 0;
        (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid), reinterpret_cast<u64>(&st), 0, 0);
    }

    const int rc = finish();
    (void)usr::sys1(usr::Nr_exit, static_cast<u64>(rc));
    for (;;) { }
}
