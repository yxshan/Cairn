/* ★ t14（verifier）：`2>&1` 在**嵌套 shell** 里还成立吗？
 *
 * 背景：`t14_cap3.log` 的确定性复现显示 —— **父进程 fork 过之后**，子进程里
 * `dup3(管道写端, 1, 0)`（目标是一个**控制台** fd）会返回 **-24（-EMFILE）**，
 * 而且失败路径会**把目标 fd 关掉**。而 shell 的 `2>&1` 正是 `dup2(1,2)`/`dup3(1,2,0)`
 * 这一类调用（目标 = 控制台 fd 2）。
 *
 * 三格（输出都从管道读，互相对照）：
 *   N1 `sh -c 'ls /nosuchfile 2>&1'`                ← 直接子 shell（第一层 fork）
 *   N2 `sh -c 'busybox sh -c "ls /nosuchfile 2>&1"'` ← **嵌套**：内层 sh 才是做重定向的那个
 *   N3 `sh -c 'busybox sh -c "ls /nosuchfile"'`      ← N2 去掉 `2>&1` 的对照
 * ⚠️ 用户程序不能有 .bss。 */

#include "probe.hpp"

using namespace v14v;

namespace {

struct Cap {
    i64 bytes = 0;
    char text[64] = {};
};

[[nodiscard]] Cap run_captured(const char* script) noexcept
{
    Cap cap{};
    u32 pfd[2] = { 0, 0 };
    if (usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(pfd), 0) != 0) { return cap; }

    char s0[8] = { 'b', 'u', 's', 'y', 'b', 'o', 'x', 0 };
    char s1[3] = { 's', 'h', 0 };
    char s2[3] = { '-', 'c', 0 };
    char s3[96] = {};
    unsigned k = 0;
    while (script[k] != 0 && k < 95) { s3[k] = script[k]; ++k; }
    char* av[5] = { s0, s1, s2, s3, 0 };

    const i64 kid = usr::sys0(usr::Nr_clone);
    if (kid == 0) {
        (void)usr::sys3(usr::Nr_dup3, static_cast<u64>(pfd[1]), 1, 0);
        (void)usr::sys4(usr::Nr_execve, reinterpret_cast<u64>("/bin/busybox"),
                        reinterpret_cast<u64>(av), 0, 0);
        (void)usr::sys1(usr::Nr_exit_group, 253);
        for (;;) { }
    }
    u64 st = 0;
    (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid), reinterpret_cast<u64>(&st), 0, 0);
    u8 buf[64] = {};
    const i64 n = usr::sys3(usr::Nr_read, static_cast<u64>(pfd[0]), reinterpret_cast<u64>(buf), 63);
    cap.bytes = n;
    for (i64 i = 0; i < n && i < 63; ++i) { cap.text[i] = static_cast<char>(buf[i]); }
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(pfd[0]));
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(pfd[1]));
    return cap;
}

void report(const char* tag, const Cap& c) noexcept
{
    es("V14V INFO ");
    es(tag);
    es("：管道 ");
    en(c.bytes);
    es(" 字节：\"");
    es(c.text);
    es("\"\n");
}

} // namespace

extern "C" void _start(long argc, char** argv) noexcept
{
    (void)argc;
    (void)argv;
    begin("探针 T14-REDIRECT2：嵌套 shell 里的 `2>&1`");

    const Cap n1 = run_captured("ls /nosuchfile 2>&1");
    report("N1 直接子 shell + 2>&1", n1);

    const Cap n2 = run_captured("busybox sh -c \"ls /nosuchfile 2>&1\"");
    report("N2 嵌套 shell（内层做 2>&1）", n2);

    const Cap n3 = run_captured("busybox sh -c \"ls /nosuchfile\"");
    report("N3 嵌套 shell 对照（无 2>&1）", n3);

    mark("N1 == N2（嵌套之后 `2>&1` 仍然把错误信息送进管道）",
         n1.bytes > 0 && n2.bytes > 0, n2.bytes);
    mark("N3 为空（没有 2>&1 的对照）", n3.bytes == 0, n3.bytes);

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
