/**
 * @brief 复核探针：真实 busybox sh 里的四件事（不看任何转述，只认行为）：
 *   S1 `X=$(busybox echo abc); echo "S1=[$X]"`           则 命令替换拿到 abc
 *   S2a 156 字节脚本末尾的标记不丢；S2b 320+ 字节也一样（argv 上限 1024）
 *   S3 命令替换不吞 stderr：`X=$(busybox sh -c 'echo OUT; echo ERR 1>&2'); echo "S3=[$X]"`
 *   S4 慢生产者：`X=$(busybox sleep 1; echo abc); echo "S4=[$X]"` 则 若读到空串，就是 20000 次上界提前判了 EOF
 * 输出一律从管道收（fd 1 = 管道，fd 2 = 控制台）。
 * ⚠️ 用户程序不能有 .bss。
 *
 * @resp    在真实 busybox sh 里验四件事：命令替换、长脚本末尾标记、命令替换不吞 stderr、慢生产者。
 * @nonresp 不看任何转述；四格的输出一律从管道收。
 * @onfail  慢生产者若读到空串，就说明读的上界提前判了 EOF —— 报出具体格号与期望值。
 */

#include "probe.hpp"

using namespace v14v;

namespace {

struct Cap {
    i64 bytes = 0;
    char text[160] = {};
};

[[nodiscard]] Cap run_capture_sh(const char* script) noexcept
{
    Cap cap{};
    u32 p[2] = { 0, 0 };
    if (usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(p), 0) != 0) { return cap; }
    char s0[8] = { 'b', 'u', 's', 'y', 'b', 'o', 'x', 0 };
    char s1[3] = { 's', 'h', 0 };
    char s2[3] = { '-', 'c', 0 };
    static char s3[1200] = { 1 };
    for (unsigned i = 0; i < 1200; ++i) { s3[i] = 0; }
    unsigned k = 0;
    while (script[k] != 0 && k < 1100) { s3[k] = script[k]; ++k; }
    char* av[5] = { s0, s1, s2, s3, 0 };
    const i64 kid = usr::sys0(usr::Nr_clone);
    if (kid == 0) {
        (void)usr::sys3(usr::Nr_dup3, static_cast<u64>(p[1]), 1, 0);
        (void)usr::sys4(usr::Nr_execve, reinterpret_cast<u64>("/bin/busybox"),
                        reinterpret_cast<u64>(av), 0, 0);
        (void)usr::sys1(usr::Nr_exit_group, 253);
        for (;;) { }
    }
    u64 st = 0;
    (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid), reinterpret_cast<u64>(&st), 0, 0);
    u8 buf[160] = {};
    const i64 n = usr::sys3(usr::Nr_read, static_cast<u64>(p[0]), reinterpret_cast<u64>(buf), 150);
    cap.bytes = n;
    for (i64 i = 0; i < n && i < 150; ++i) { cap.text[i] = static_cast<char>(buf[i]); }
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(p[0]));
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(p[1]));
    return cap;
}

/* exec /bin/echo 带 n 个参数，收它的 stdout（用来测 argv 条数上限）。 */
[[nodiscard]] Cap run_echo_args(int n) noexcept
{
    Cap cap{};
    u32 p[2] = { 0, 0 };
    if (usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(p), 0) != 0) { return cap; }
    static char args[12][4] = { { 1 } };
    char a0[5] = { 'e', 'c', 'h', 'o', 0 };
    char* av[14] = {};
    av[0] = a0;
    for (int i = 0; i < n && i < 12; ++i) {
        args[i][0] = 'a';
        args[i][1] = static_cast<char>('1' + i);
        args[i][2] = 0;
        av[i + 1] = args[i];
    }
    av[n + 1] = 0;
    const i64 kid = usr::sys0(usr::Nr_clone);
    if (kid == 0) {
        (void)usr::sys3(usr::Nr_dup3, static_cast<u64>(p[1]), 1, 0);
        (void)usr::sys4(usr::Nr_execve, reinterpret_cast<u64>("/bin/echo"),
                        reinterpret_cast<u64>(av), 0, 0);
        (void)usr::sys1(usr::Nr_exit_group, 253);
        for (;;) { }
    }
    u64 st = 0;
    (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid), reinterpret_cast<u64>(&st), 0, 0);
    u8 buf[128] = {};
    const i64 got = usr::sys3(usr::Nr_read, static_cast<u64>(p[0]), reinterpret_cast<u64>(buf), 120);
    cap.bytes = got;
    for (i64 i = 0; i < got && i < 120; ++i) { cap.text[i] = static_cast<char>(buf[i]); }
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(p[0]));
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(p[1]));
    return cap;
}

[[nodiscard]] bool has(const char* hay, const char* needle) noexcept
{
    for (unsigned i = 0; hay[i] != 0; ++i) {
        unsigned j = 0;
        while (needle[j] != 0 && hay[i + j] == needle[j]) { ++j; }
        if (needle[j] == 0) { return true; }
    }
    return false;
}

/* 数一段文本里出现了几个 a1..a9 这样的标记。 */
[[nodiscard]] int count_args(const char* t) noexcept
{
    int n = 0;
    for (int i = 0; i < 12; ++i) {
        const char needle[3] = { 'a', static_cast<char>('1' + i), 0 };
        if (has(t, needle)) { ++n; }
    }
    return n;
}


void report(const char* tag, const Cap& c) noexcept
{
    es("V14V INFO ");
    es(tag);
    es("：");
    en(c.bytes);
    es(" 字节：\"");
    es(c.text);
    es("\"\n");
}

/* 拼一个 "注释填充 + 末尾标记" 的脚本（注释长度可控，用来压 argv 上限）。 */
void build_long_script(char* out, unsigned pad, const char* marker) noexcept
{
    unsigned n = 0;
    out[n++] = '#';
    for (unsigned i = 0; i < pad; ++i) { out[n++] = 'x'; }
    out[n++] = '\n';
    const char* pre = "echo ";
    for (unsigned i = 0; pre[i] != 0; ++i) { out[n++] = pre[i]; }
    for (unsigned i = 0; marker[i] != 0; ++i) { out[n++] = marker[i]; }
    out[n] = 0;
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
    begin("探针 T19-SH：命令替换 / argv 长度 / stderr 不混入 / 慢生产者");

    /* S1 命令替换 */
    const Cap s1 = run_capture_sh("X=$(busybox echo abc); echo \"S1=[$X]\"");
    report("S1 命令替换", s1);
    mark("S1 $(busybox echo abc) 拿到 abc", has(s1.text, "S1=[abc]"), s1.bytes);

    /* S2 长脚本不截断（156B 与 320+B） */
    {
        static char script[600] = { 1 };
        build_long_script(script, 140, "T19-L156-OK");
        unsigned len = 0;
        while (script[len] != 0) { ++len; }
        es("V14V INFO S2a 脚本长度 = ");
        en(len);
        es(" 字节\n");
        const Cap c = run_capture_sh(script);
        report("S2a 156B 级脚本", c);
        mark("S2a 156B 级脚本末尾标记出现", has(c.text, "T19-L156-OK"), c.bytes);
    }
    {
        static char script[600] = { 1 };
        build_long_script(script, 320, "T19-L320-OK");
        unsigned len = 0;
        while (script[len] != 0) { ++len; }
        es("V14V INFO S2b 脚本长度 = ");
        en(len);
        es(" 字节\n");
        const Cap c = run_capture_sh(script);
        report("S2b 320B 级脚本", c);
        mark("S2b 320B 级脚本末尾标记出现", has(c.text, "T19-L320-OK"), c.bytes);
    }

    /* S3 stderr 不许混进命令替换的结果 */
    const Cap s3 = run_capture_sh("X=$(busybox sh -c 'echo OUT; echo ERR 1>&2'); echo \"S3=[$X]\"");
    report("S3 命令替换里的 stderr", s3);
    mark("S3 结果里只有 OUT（ERR 走控制台、没被吞进 $()）",
         has(s3.text, "S3=[OUT]") && !has(s3.text, "ERR"), s3.bytes);

    /* S4 慢生产者（1 秒）—— 若被 20000 次上界提前判 EOF，这里会是空串 */
    const Cap s4 = run_capture_sh("X=$(busybox sleep 1; echo abc); echo \"S4=[$X]\"");
    report("S4 慢生产者 sleep 1", s4);
    mark("S4 慢生产者（1 秒）之后命令替换仍然拿到 abc", has(s4.text, "S4=[abc]"), s4.bytes);

    /* S5 超过 1024 的脚本：是报错，还是静默截断？ */
    {
        static char script[1200] = { 1 };
        unsigned n = 0;
        const char* pre = "echo S5-FIRST\n# ";
        for (unsigned i = 0; pre[i] != 0; ++i) { script[n++] = pre[i]; }
        for (unsigned i = 0; i < 1050; ++i) { script[n++] = 'p'; }
        const char* tail = "\necho S5-LAST";
        for (unsigned i = 0; tail[i] != 0; ++i) { script[n++] = tail[i]; }
        script[n] = 0;
        es("V14V INFO S5 脚本长度 = ");
        en(n);
        es(" 字节（1024 上限之外，末尾有 echo S5-LAST）\n");
        const Cap c = run_capture_sh(script);
        report("S5 超长脚本", c);
        mark("S5 超长脚本：第一段执行了", has(c.text, "S5-FIRST"), c.bytes);
        mark("S5 超长脚本：末尾标记**出现**（= 没有静默截断）", has(c.text, "S5-LAST"), c.bytes);
    }

    /* S6 argv 条数上限：/bin/echo 带 10 个参数，看它收到几个 */
    {
        const Cap c = run_echo_args(10);
        report("S6 /bin/echo 带 10 个参数", c);
        const int got = count_args(c.text);
        es("V14V INFO S6 回显里能数出的参数个数 = ");
        en(got);
        es("（期望 10）\n");
        mark("S6 argv 条数上限 >= 10（不是 8）", got == 10, got);
    }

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
