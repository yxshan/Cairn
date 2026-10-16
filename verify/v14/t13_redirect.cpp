/**
 * @brief 验收探针：shell 的重定向必须真的工作 —— 用真实 busybox 实测 `2>&1`。
 *
 * 为什么必须用"管道捕获"而不是"看输出"：我们的 fd 1 与 fd 2 都是控制台，
 * 所以 `2>&1` 成功与失败在串口上的样子一模一样（都看得见）。
 * 做法：父进程建管道，子进程把管道写端装到 fd 1（`dup3(管道写端, 1, 0)`），
 * 再 execve `busybox sh -c '<脚本>'`，于是 sh 的 stdout 进管道：
 *   · `ls /nosuchfile 2>&1`：错误信息走 stderr，而 stderr 被 sh 复制成 stdout，进管道；
 *   · 对照 `ls /nosuchfile`（没有 2>&1）：错误信息留在 stderr，管道为空。
 * 这一对判据互相证伪：只有 `dup3(1,2)` 真的成功时，第一条才有内容。
 *
 * （管道的 `read` 在 v1 是"空就回 0"而不是阻塞 —— B3-3 之前的已知行为，
 *   所以这里用 `wait4(WNOHANG)` + `sched_yield` 轮询，而不是假设阻塞读。
 * ⚠️ 用户程序不能有 `.bss`。
 *
 * @resp    用管道捕获真实 busybox 的 `2>&1`：错误信息进管道 = 重定向生效，管道空 = 没生效。
 * @nonresp 不看串口输出（fd 1 与 fd 2 都是控制台时，成败在串口上长得一样）。
 * @onfail  两条互斥判据必须一条有内容、一条为空；同真同假都算判据空转，直接判否。
 * @see `t13`（本文件就是那一轮的验收探针）
 */

#include "probe.hpp"

using namespace v14v;

namespace {

[[nodiscard]] bool contains(const char* hay, const char* needle) noexcept
{
    for (u64 i = 0; hay[i] != 0; ++i) {
        u64 j = 0;
        while (needle[j] != 0 && hay[i + j] == needle[j]) { ++j; }
        if (needle[j] == 0) { return true; }
    }
    return false;
}

/* 跑 `busybox sh -c <script>`，把它的 stdout 收进 buf；返回字节数。 */
[[nodiscard]] u64 capture_sh(const char* script, char* buf, u64 cap, i64* out_status) noexcept
{
    u32 pfd[2] = { 0, 0 };
    *out_status = -1;
    if (usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(pfd), 0) != 0) { return 0; }

    const i64 kid = usr::sys0(usr::Nr_clone);
    if (kid < 0) { return 0; }
    if (kid == 0) {
        (void)usr::sys1(usr::Nr_close, static_cast<u64>(pfd[0]));
        /*  这就是 `> file` 与 shell 内部重定向的形状：把 fd 1 接到别处 */
        (void)usr::sys3(usr::Nr_dup3, static_cast<u64>(pfd[1]), 1, 0);
        (void)usr::sys1(usr::Nr_close, static_cast<u64>(pfd[1]));
        static char b0[] = "busybox";
        static char b1[] = "sh";
        static char b2[] = "-c";
        static char sc[160] = { ' ' };          // 非零初值 则 .data（用户程序不能有 .bss）
        unsigned k = 0;
        while (script[k] != 0 && k < sizeof(sc) - 1) { sc[k] = script[k]; ++k; }
        sc[k] = 0;
        static char* av[5] = { b0, b1, b2, sc, nullptr };
        (void)usr::sys4(usr::Nr_execve, reinterpret_cast<u64>("/bin/busybox"),
                        reinterpret_cast<u64>(av), 0, 0);
        (void)usr::sys1(usr::Nr_exit_group, 253);
        for (;;) { }
    }

    (void)usr::sys1(usr::Nr_close, static_cast<u64>(pfd[1]));
    u64 n = 0;
    for (;;) {
        if (n + 1 < cap) {
            const i64 r = usr::sys3(usr::Nr_read, static_cast<u64>(pfd[0]),
                                    reinterpret_cast<u64>(buf + n), cap - 1 - n);
            if (r > 0) { n += static_cast<u64>(r); continue; }
        }
        u64 ws = 0;
        const i64 w = usr::sys4(usr::Nr_wait4, static_cast<u64>(kid),
                                reinterpret_cast<u64>(&ws), 1 /*WNOHANG*/, 0);
        if (w == kid) { *out_status = static_cast<i64>(ws); break; }
        (void)usr::sys0(usr::Nr_sched_yield);
    }
    /* 排空管道里剩下的（非阻塞读：空了就回 0） */
    for (int k = 0; k < 64 && n + 1 < cap; ++k) {
        const i64 r = usr::sys3(usr::Nr_read, static_cast<u64>(pfd[0]),
                                reinterpret_cast<u64>(buf + n), cap - 1 - n);
        if (r <= 0) { break; }
        n += static_cast<u64>(r);
    }
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(pfd[0]));
    buf[n] = 0;
    return n;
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
    begin("探针 T13-REDIRECT：shell 的 `2>&1` 必须真的工作（G2）");

    /* 1.  `2>&1`：stderr 被复制成 stdout，内容进管道 */
    static char cap1[512] = { ' ' };
    i64 st1 = 0;
    const u64 n1 = capture_sh("ls /nosuchfile 2>&1", cap1, sizeof(cap1), &st1);
    es("V14V INFO 捕获（ls /nosuchfile 2>&1） = \"");
    (void)usr::sys3(usr::Nr_write, 2, reinterpret_cast<u64>(cap1), n1);
    es("\"\n");
    es("V14V INFO 子进程 wait 状态 = "); en(st1); es("\n");
    mark("`2>&1` 把 stderr 送进了 stdout（管道收到内容）", n1 > 0, static_cast<i64>(n1));
    mark("捕获到的内容提到那个不存在的名字", contains(cap1, "nosuchfile"), 0);

    /* 2.  对照：没有 `2>&1`，错误留在 stderr（控制台）则 管道必须为空 */
    static char cap2[512] = { ' ' };
    i64 st2 = 0;
    const u64 n2 = capture_sh("ls /nosuchfile", cap2, sizeof(cap2), &st2);
    es("V14V INFO 对照捕获（ls /nosuchfile，无 2>&1） = \"");
    (void)usr::sys3(usr::Nr_write, 2, reinterpret_cast<u64>(cap2), n2);
    es("\"\n");
    mark("对照：没有 2>&1 时管道为空（证明上一条不是空转）", n2 == 0, static_cast<i64>(n2));

    const int rc = finish();
    (void)usr::sys1(usr::Nr_exit, static_cast<u64>(rc));
    for (;;) { }
}
