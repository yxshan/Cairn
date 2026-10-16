/**
 * @brief 独立探针：`FD_CLOEXEC` 的兑现，以及"失败的 execve 不关 fd"这一条。
 *
 * 三格，全部用行为判定（不引用任何转述）：
 *   A. 置 `FD_CLOEXEC` 后 execve `/bin/cloexec` 则 被 exec 出来的新映像检查 fd 9：
 *      必须 `-EBADF`（子进程 exit 0，日志里是 `cloexec: OK …`）。
 *   B. 判别力对照：同样 execve `/bin/cloexec`，但不置 `FD_CLOEXEC` 则 新映像必须看到
 *      fd 9 仍然存在（子进程 exit 1，日志里是 `cloexec: FAIL …`）。
 *      则 若 A、B 的结论相同，说明 `/bin/cloexec` 的判据是硬编码的，A 不能算证据。
 *   C. 失败路径不关：在本进程置 `FD_CLOEXEC` 之后 execve 一个不存在的路径
 *      （必然失败、返回 -ENOENT）则 fd 9 必须原样还在（`F_GETFD` 仍带 CLOEXEC、还能读）。
 *      Linux 也是这么定义的：失败的 execve 不动 fd 表。
 * ⚠️ 用户程序不能有 .bss。
 *
 * @resp    行为判定 `FD_CLOEXEC` 的兑现：置位后 execve 则新映像必须看不到它；不置位则必须看到（判别力对照）；失败的 execve 必须一个 fd 都不关。
 * @nonresp 不引用任何转述；三格全部用 `/bin/cloexec` 的实际退出码与日志判定。
 * @onfail  若 A 与 B 结论相同，说明 `/bin/cloexec` 的判据是硬编码的，两格都不算证据 —— 报出这一点。
 */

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

/**
 * @brief 探针入口：跑完本文件的全部判据后以 0/1 退出。
 *
 * @param[in] argc 参数个数（多数探针只用它判"是不是被 exec 出来的第 2 个实例"）。
 * @param[in] argv 参数（同上；不解析成配置）。
 *
 * @post 判据全过则 `sys_exit(0)`，任一判据失败则退出码非 0，且每一格都在日志里各占一行。
 * @note 判据的构造理由与"失败长什么样"写在文件头的文档块里：探针的价值在于
 *       "缺陷存在时它必须变红"，所以每一格都要能单独指认。
 */
extern "C" void _start(long argc, char** argv) noexcept
{
    (void)argc;
    (void)argv;
    begin("探针 T14-CLOEXEC：FD_CLOEXEC 的兑现 / 对照 / 失败路径");

    // A 格：置位之后 exec，新映像必须看不到 fd 9。
    // 单看这一格不足以当证据：如果 `/bin/cloexec` 里的期望值是硬编码的，它会永远这样报。
    // 所以必须与 B 格成对读 —— 两格结论必须相反，否则两格都不算证据。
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

    // B 格：判别力对照。同一份程序、同一个 fd，唯一差别是有没有置 CLOEXEC。
    // 期望新映像看到 fd 9 仍然在（子进程 exit 1 是它按契约报 FAIL 的意思）。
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

    // C 格：失败的 execve 不能关掉任何 fd —— POSIX 与 Linux 都这么定义。


    // 用"execve 一个不存在的路径"来构造必然失败，再回读 fd 9：


    // 它必须原样还在（`F_GETFD` 仍带 CLOEXEC、也仍然可读）。


    // 这一格防的是"execve 一开始就把 cloexec 的 fd 都关掉、失败了也不回滚"。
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

    /* 给引导的父进程门禁一个 fork */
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
