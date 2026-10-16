/* ★ t14（verifier）追查探针：`2>&1` 那条判据到底在测什么。
 *
 * 起因（我自己的观测，见 docs/v1/t14-raw/t14_redirect.log）：`sh -c 'ls /nosuchfile 2>&1'`
 * 的管道里有 29 字节，而 `sh -c 'ls /nosuchfile'` 的管道**空**、控制台里也**没有**那行。
 * 但 `/bin/ls` 的错误信息是 `usr::write_str` 打到 **fd 1** 的（`user/ls.cpp:15`），
 * 两格的 fd 1 都应该是管道 ⇒ 按"stderr vs stdout"来解释是**说不通**的。
 * 这条探针把变量拆开，逐格测字节数：
 *   V1  `sh -c 'ls /nosuchfile 2>&1'`（= 原 ①）
 *   V2  `sh -c 'ls /nosuchfile'`（= 原 ②）
 *   V3  直接 execve `/bin/ls`（不经 busybox），fd 1 = 管道
 *   V4  `sh -c 'ls /nosuchfile'`，但**探针自己**把管道也接到 fd 2（隔离"谁来 dup fd 2"）
 *   V5  V2 但父进程在 wait4 **之前**先轮询读一次（看数据是不是在收尸时丢的）
 * ⚠️ 用户程序不能有 .bss。 */

#include "probe.hpp"

using namespace v14v;

namespace {

struct Capture {
    i64 bytes = 0;
    char text[64] = {};
};

/* dup_fd2=true：探针自己把管道接到 fd 2；direct_ls=true：直接 exec /bin/ls（不经 sh）；
 * poll_before_wait=true：wait4 之前先 yield+read 若干轮。 */
[[nodiscard]] Capture run(bool direct_ls, bool dup_fd2, bool poll_before_wait,
                          const char* script) noexcept
{
    Capture cap{};
    u32 pfd[2] = { 0, 0 };
    if (usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(pfd), 0) != 0) { return cap; }

    char b0[8] = { 'b', 'u', 's', 'y', 'b', 'o', 'x', 0 };
    char s1[3] = { 's', 'h', 0 };
    char s2[3] = { '-', 'c', 0 };
    char s3[80] = {};
    unsigned k = 0;
    while (script[k] != 0 && k < 79) { s3[k] = script[k]; ++k; }
    char l0[3] = { 'l', 's', 0 };
    char l1[20] = { '/', 'n', 'o', 's', 'u', 'c', 'h', 'f', 'i', 'l', 'e', 0 };
    char* sh_av[5] = { b0, s1, s2, s3, 0 };
    char* ls_av[3] = { l0, l1, 0 };

    const i64 kid = usr::sys0(usr::Nr_clone);
    if (kid == 0) {
        (void)usr::sys3(usr::Nr_dup3, static_cast<u64>(pfd[1]), 1, 0);        // stdout → 管道
        if (dup_fd2) { (void)usr::sys3(usr::Nr_dup3, 1, 2, 0); }              // 探针自己接 fd 2
        if (direct_ls) {
            (void)usr::sys4(usr::Nr_execve, reinterpret_cast<u64>("/bin/ls"),
                            reinterpret_cast<u64>(ls_av), 0, 0);
        } else {
            (void)usr::sys4(usr::Nr_execve, reinterpret_cast<u64>("/bin/busybox"),
                            reinterpret_cast<u64>(sh_av), 0, 0);
        }
        es("V14V: child execve FAILED\n");
        (void)usr::sys1(usr::Nr_exit_group, 253);
        for (;;) { }
    }

    i64 before = 0;
    if (poll_before_wait) {
        /* 轮询：让子进程先跑，再从管道里捞（wait4 之前） */
        char tmp[64] = {};
        for (int i = 0; i < 30; ++i) {
            (void)usr::sys0(usr::Nr_sched_yield);
            const i64 n = usr::sys3(usr::Nr_read, static_cast<u64>(pfd[0]),
                                    reinterpret_cast<u64>(tmp), 63);
            if (n > 0) { before += n; break; }
        }
    }

    u64 st = 0;
    (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid), reinterpret_cast<u64>(&st), 0, 0);

    u8 buf[64] = {};
    const i64 n = usr::sys3(usr::Nr_read, static_cast<u64>(pfd[0]), reinterpret_cast<u64>(buf), 63);
    cap.bytes = n + (before > 0 ? 0 : 0);
    if (before > 0) {
        /* 之前已经捞到了：用它当内容 */
        cap.bytes = before;
    } else if (n > 0) {
        for (i64 i = 0; i < n && i < 63; ++i) { cap.text[i] = static_cast<char>(buf[i]); }
    }
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(pfd[0]));
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(pfd[1]));

    /* 原始证据：把状态也带出来（1 = 子进程正常退出码 1） */
    if (cap.bytes == 0) {
        cap.text[0] = '?';
        cap.text[1] = static_cast<char>('0' + ((st >> 8) & 0x7));
    }
    return cap;
}

void report(const char* name, const Capture& c) noexcept
{
    es("V14V INFO ");
    es(name);
    es("：管道字节数 = ");
    en(c.bytes);
    es("；内容 = \"");
    es(c.text);
    es("\"\n");
}

} // namespace

extern "C" void _start(long argc, char** argv) noexcept
{
    (void)argc;
    (void)argv;
    begin("探针 T14-CAPTURE：拆开 `2>&1` 那格的变量");

    report("V1 sh -c 'ls /nosuchfile 2>&1'", run(false, false, false, "ls /nosuchfile 2>&1"));
    report("V2 sh -c 'ls /nosuchfile'", run(false, false, false, "ls /nosuchfile"));
    report("V3 直接 exec /bin/ls（无 busybox）", run(true, false, false, ""));
    report("V4 sh -c 'ls /nosuchfile'，探针自己 dup fd2", run(false, true, false, "ls /nosuchfile"));
    report("V5 = V2 但在 wait4 之前轮询读", run(false, false, true, "ls /nosuchfile"));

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
