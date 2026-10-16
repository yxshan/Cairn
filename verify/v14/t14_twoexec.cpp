/* ★ t14（verifier）：把 t14_redirect2（嵌套 shell 里 `2>&1` 报 "Bad file descriptor"）的
 * 责任面拆开：**内核在连续两次 execve 之后，还把 dup 来的管道 fd 1 留着吗？**
 * 全程没有 busybox，只有 /init 自己两次 exec（argv[1] = "1" / "2"）：
 *   引导实例：pipe2 → fork → 子进程 dup3(管道写端, 1, 0) → execve("/init", {"init","1"})
 *   实例 "1"：报告 fd 1 的状态 + write(1)，再 execve("/init", {"init","2"})
 *   实例 "2"：再报告一次 fd 1 的状态
 * ⚠️ 用户程序不能有 .bss。 */

#include "probe.hpp"

using namespace v14v;

namespace {

void dump(const char* tag) noexcept
{
    es("V14V INFO 实例[");
    es(tag);
    es("]：fcntl(1,F_GETFD) = ");
    en(usr::sys3(usr::Nr_fcntl, 1, 1 /*F_GETFD*/, 0));
    es("；fcntl(1,F_GETFL) = ");
    en(usr::sys3(usr::Nr_fcntl, 1, 3 /*F_GETFL*/, 0));
    es("；write(1,\"WW\") = ");
    en(usr::sys3(usr::Nr_write, 1, reinterpret_cast<u64>("WW"), 2));
    es("\n");
}

} // namespace

extern "C" void _start(long argc, char** argv) noexcept
{
    const int stage = (argc >= 2 && argv[1] != nullptr && argv[1][0] == '1') ? 1
                    : (argc >= 2 && argv[1] != nullptr && argv[1][0] == '2') ? 2 : 0;

    if (stage == 1) {                       /* ---------- 第一次 exec 出来的映像 ---------- */
        dump("1st exec");
        char p[6] = { '/', 'i', 'n', 'i', 't', 0 };
        char a0[5] = { 'i', 'n', 'i', 't', 0 };
        char a1[2] = { '2', 0 };
        char* av[3] = { a0, a1, 0 };
        (void)usr::sys4(usr::Nr_execve, reinterpret_cast<u64>(p),
                        reinterpret_cast<u64>(av), 0, 0);
        es("V14V INFO 第二次 execve 失败\n");
        (void)usr::sys1(usr::Nr_exit, 0);
        for (;;) { }
    }
    if (stage == 2) {                       /* ---------- 第二次 exec 出来的映像 ---------- */
        dump("2nd exec");
        (void)usr::sys1(usr::Nr_exit, 0);
        for (;;) { }
    }

    begin("探针 T14-TWOEXEC：连续两次 execve 之后 dup 来的 fd 1 还在吗");

    u32 pfd[2] = { 0, 0 };
    if (usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(pfd), 0) != 0) {
        const int r = finish(); (void)usr::sys1(usr::Nr_exit, static_cast<u64>(r)); for (;;) { }
    }
    const i64 kid = usr::sys0(usr::Nr_clone);
    if (kid == 0) {
        (void)usr::sys3(usr::Nr_dup3, static_cast<u64>(pfd[1]), 1, 0);
        char p[6] = { '/', 'i', 'n', 'i', 't', 0 };
        char a0[5] = { 'i', 'n', 'i', 't', 0 };
        char a1[2] = { '1', 0 };
        char* av[3] = { a0, a1, 0 };
        (void)usr::sys4(usr::Nr_execve, reinterpret_cast<u64>(p),
                        reinterpret_cast<u64>(av), 0, 0);
        es("V14V INFO 第一次 execve 失败\n");
        (void)usr::sys1(usr::Nr_exit, 0);
        for (;;) { }
    }
    u64 st = 0;
    (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid), reinterpret_cast<u64>(&st), 0, 0);
    u8 buf[64] = {};
    const i64 n = usr::sys3(usr::Nr_read, static_cast<u64>(pfd[0]), reinterpret_cast<u64>(buf), 63);
    es("V14V INFO 父进程从管道读到 ");
    en(n);
    es(" 字节：\"");
    for (i64 i = 0; i < n && i < 40; ++i) { const char c[2] = { static_cast<char>(buf[i]), 0 }; es(c); }
    es("\"\n");
    mark("两次 execve 之后 write(fd1) 仍然落进管道（4 字节 = 两次 WW）", n == 4, n);

    {
        const i64 kid2 = usr::sys0(usr::Nr_clone);
        if (kid2 == 0) { (void)usr::sys1(usr::Nr_exit, 0); for (;;) { } }
        u64 st2 = 0;
        (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid2), reinterpret_cast<u64>(&st2), 0, 0);
    }

    const int rc = finish();
    (void)usr::sys1(usr::Nr_exit, static_cast<u64>(rc));
    for (;;) { }
}
