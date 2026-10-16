/* ★ t14（verifier）独立探针：G2 的 **busybox 端** 证据 —— `2>&1` 到底有没有生效。
 *
 * 为什么必须自己做：t13 的日志只能说明"它那次跑出来 29 字节"。这条判据的要害是**互斥**：
 *   ① 有 `2>&1`：`ls` 的错误信息进**管道**（管道字节数 > 0）；
 *   ② 没有 `2>&1`：同一个错误信息走**控制台**（管道字节数 == 0，而信息出现在串口日志里）。
 * 两条必须**一个有一个空**，否则判据是空转（永远为真或永远为假）。
 *
 * 实现：父进程建管道 → fork → 子进程 `dup3(pipe_w, 1, 0)` 后 execve busybox sh → 父进程
 * 收尸后读管道。内核的 `pipe_read` 在空时返回 0（不阻塞），所以对照组不会挂住。
 * ⚠️ 用户程序不能有 .bss。 */

#include "probe.hpp"

using namespace v14v;

namespace {

struct Capture {
    i64 bytes = 0;
    char text[64] = {};
};

/* 跑一次 `busybox sh -c <script>`，stdout 接到管道，返回从管道读到的字节数与前 63 字节。 */
[[nodiscard]] Capture run_captured(const char* script) noexcept
{
    Capture cap{};
    u32 pfd[2] = { 0, 0 };
    if (usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(pfd), 0) != 0) { return cap; }

    char s0[8] = { 'b', 'u', 's', 'y', 'b', 'o', 'x', 0 };
    char s1[3] = { 's', 'h', 0 };
    char s2[3] = { '-', 'c', 0 };
    char s3[80] = {};
    unsigned k = 0;
    while (script[k] != 0 && k < 79) { s3[k] = script[k]; ++k; }
    s3[k] = 0;
    char* av[5] = { s0, s1, s2, s3, 0 };

    const i64 kid = usr::sys0(usr::Nr_clone);
    if (kid == 0) {
        (void)usr::sys3(usr::Nr_dup3, static_cast<u64>(pfd[1]), 1, 0);   // stdout → 管道
        (void)usr::sys4(usr::Nr_execve, reinterpret_cast<u64>("/bin/busybox"),
                        reinterpret_cast<u64>(av), 0, 0);
        es("V14V: child execve FAILED\n");
        (void)usr::sys1(usr::Nr_exit_group, 253);
        for (;;) { }
    }
    u64 st = 0;
    (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid), reinterpret_cast<u64>(&st), 0, 0);

    u8 buf[64] = {};
    const i64 n = usr::sys3(usr::Nr_read, static_cast<u64>(pfd[0]), reinterpret_cast<u64>(buf), 63);
    cap.bytes = n;
    if (n > 0) {
        for (i64 i = 0; i < n && i < 63; ++i) { cap.text[i] = static_cast<char>(buf[i]); }
    }
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(pfd[0]));
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(pfd[1]));
    return cap;
}

[[nodiscard]] bool contains(const char* hay, const char* needle) noexcept
{
    for (unsigned i = 0; hay[i] != 0; ++i) {
        unsigned j = 0;
        while (needle[j] != 0 && hay[i + j] == needle[j]) { ++j; }
        if (needle[j] == 0) { return true; }
    }
    return false;
}

} // namespace

extern "C" void _start(long argc, char** argv) noexcept
{
    (void)argc;
    (void)argv;
    begin("探针 T14-REDIRECT：busybox `2>&1` 的互斥对照");

    /* ① 有 `2>&1` */
    const Capture a = run_captured("ls /nosuchfile 2>&1");
    es("V14V INFO 有 2>&1：管道字节数 = ");
    en(a.bytes);
    es("；内容 = \"");
    es(a.text);
    es("\"\n");
    mark("有 `2>&1`：ls 的错误信息进了管道（字节数 > 0 且含 nosuchfile）",
         a.bytes > 0 && contains(a.text, "nosuchfile"), a.bytes);

    /* ② 对照：没有 `2>&1` ⇒ 管道必须为空，错误信息走控制台（串口日志里能看到） */
    const Capture b = run_captured("ls /nosuchfile");
    es("V14V INFO 无 2>&1：管道字节数 = ");
    en(b.bytes);
    es("；内容 = \"");
    es(b.text);
    es("\"\n");
    mark("没有 `2>&1`：管道为空（错误信息走控制台）", b.bytes == 0, b.bytes);

    /* ③ 互斥（显式的两两对照，避免"两条都恒真"的空转判据） */
    mark("两组互斥：一组 >0、一组 ==0",
         (a.bytes > 0) != (b.bytes > 0), a.bytes - b.bytes);

    const int rc = finish();
    (void)usr::sys1(usr::Nr_exit, static_cast<u64>(rc));
    for (;;) { }
}
