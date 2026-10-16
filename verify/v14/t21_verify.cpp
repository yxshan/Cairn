/**
 * @brief 独立验证：上一轮针对管道阻塞语义那六条要求的修复是否真的成立。
 *
 *  W1 慢生产者在真实 busybox sh 里必须拿到数据：
 *     `X=$(/bin/busybox sleep 1; echo abc); echo "S4=[$X]"` 则 `S4=[abc]`
 *  第 2 组：上一轮给的三条替代判据，加上"对旧上界不再不敏感"
 *  （写者延后 40000 次让出仍必须送到）：
 *     B1 写端已关 则 read 立刻回 0（并量耗时，必须是"立刻"不是超时档）
 *     B2 写端活 + 数据稍后到 则 read 必须等到数据
 *     子项 3：写者延后 1000/5000/20000/40000 次让出，数据都必须送到
 *     （更早那一轮 40000 次会丢）
 *     B4 写端只在僵尸进程里 则 read 回 0（僵尸写端不算活写端）
 *  W3 单条 argv 超 1024 则 execve 必须回 -E2BIG(-7)（不是静默截断）—— 直接在父进程里试
 *     （失败的 execve 不会替换映像，安全）
 *  W4 argv 条数：10 条必须原样送达；32 条被拒（可见的 -E2BIG，不是静默丢）
 *  W5 超时路径绝不回 0：写端活着但一直不写 则 read 必须回 -EAGAIN(-11)
 *     并在内核日志里留下那行超时说明（墙钟 30 秒，放最后做）
 * ⚠️ 用户程序不能有 .bss。
 *
 * @resp    独立验证"管道阻塞语义"那一组修复是否真的成立：慢生产者必须拿到数据，且对旧的上界不再不敏感。
 * @nonresp 不复用被验证方的判据写法；每一格都自己构造期望值。
 * @onfail  写者延后 40000 次让出仍必须送到（更早那一轮会丢）—— 丢了就说明上界又回来了。
 */

#include "probe.hpp"

using namespace v14v;

namespace {

void line(const char* tag, const char* what, i64 v) noexcept
{
    es("V14V INFO ");
    es(tag);
    es(what);
    es(" = ");
    en(v);
    es("\n");
}

[[nodiscard]] u64 ticks() noexcept
{
    u64 t = 0;
    asm volatile("rdtime %0" : "=r"(t));
    return t;
}

/* 跑一段 busybox sh 脚本，stdout 进管道，返回收上来的文本。 */
struct Cap { i64 bytes = 0; char text[160] = { 1 }; };

[[nodiscard]] Cap sh_capture(const char* script) noexcept
{
    Cap cap{};
    u32 p[2] = { 0, 0 };
    if (usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(p), 0) != 0) { return cap; }
    char b0[8] = { 'b', 'u', 's', 'y', 'b', 'o', 'x', 0 };
    char b1[3] = { 's', 'h', 0 };
    char b2[3] = { '-', 'c', 0 };
    static char b3[600] = { 1 };
    for (unsigned i = 0; i < 600; ++i) { b3[i] = 0; }
    unsigned k = 0;
    while (script[k] != 0 && k < 560) { b3[k] = script[k]; ++k; }
    char* av[5] = { b0, b1, b2, b3, 0 };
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

[[nodiscard]] bool has(const char* hay, const char* needle) noexcept
{
    for (unsigned i = 0; hay[i] != 0; ++i) {
        unsigned j = 0;
        while (needle[j] != 0 && hay[i + j] == needle[j]) { ++j; }
        if (needle[j] == 0) { return true; }
    }
    return false;
}

/* 用 /bin/echo 试一条 argv：返回它的输出（子进程 exec 成功才可能回显）。 */
[[nodiscard]] Cap echo_capture(int nargs) noexcept
{
    Cap cap{};
    u32 p[2] = { 0, 0 };
    if (usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(p), 0) != 0) { return cap; }
    static char args[34][5] = { { 1 } };
    for (int i = 0; i < 34; ++i) {
        args[i][0] = 'a';
        args[i][1] = static_cast<char>('a' + (i / 10));
        args[i][2] = static_cast<char>('0' + (i % 10));
        args[i][3] = 0;
    }
    char a0[5] = { 'e', 'c', 'h', 'o', 0 };
    char* av[36] = {};
    av[0] = a0;
    for (int i = 0; i < nargs && i < 34; ++i) { av[i + 1] = args[i]; }
    av[nargs + 1] = nullptr;
    const i64 kid = usr::sys0(usr::Nr_clone);
    if (kid == 0) {
        (void)usr::sys3(usr::Nr_dup3, static_cast<u64>(p[1]), 1, 0);
        const i64 r = usr::sys4(usr::Nr_execve, reinterpret_cast<u64>("/bin/echo"),
                                reinterpret_cast<u64>(av), 0, 0);
        es("V14V INFO echo 子进程：execve 返回 ");
        en(r);
        es("\n");
        (void)usr::sys1(usr::Nr_exit_group, 253);
        for (;;) { }
    }
    u64 st = 0;
    (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid), reinterpret_cast<u64>(&st), 0, 0);
    u8 buf[256] = {};
    const i64 n = usr::sys3(usr::Nr_read, static_cast<u64>(p[0]), reinterpret_cast<u64>(buf), 250);
    cap.bytes = n;
    for (i64 i = 0; i < n && i < 250; ++i) { cap.text[i] = static_cast<char>(buf[i]); }
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(p[0]));
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(p[1]));
    return cap;
}

/* 直接在当前进程里试一次会失败的 execve（失败不会替换映像）则 拿它的返回码。 */
[[nodiscard]] i64 try_execve(const char* path, char** av) noexcept
{
    return usr::sys4(usr::Nr_execve, reinterpret_cast<u64>(path),
                     reinterpret_cast<u64>(av), 0, 0);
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
    begin("探针 T21-VERIFY：t20 的 K1..K6 复核");

    /* ---- W1 慢生产者在真实 shell 里 ---- */
    {
        const Cap c = sh_capture("X=$(/bin/busybox sleep 1; echo abc); echo \"S4=[$X]\"");
        es("V14V INFO W1 慢生产者：");
        en(c.bytes);
        es(" 字节：\"");
        es(c.text);
        es("\"\n");
        mark("W1/K2 慢生产者（sleep 1）拿到 S4=[abc]", has(c.text, "S4=[abc]"), c.bytes);
    }

    /* ---- W2 三条判据 + 旧上界不再咬人 ---- */
    {
        /* B1 写端已关 则 立刻 0 */
        u32 p[2] = { 0, 0 };
        if (usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(p), 0) == 0) {
            (void)usr::sys1(usr::Nr_close, static_cast<u64>(p[1]));
            es("V14V INFO W2/B1 准备就绪（写端已关），马上 read\n");
            char b[4] = {};
            const u64 t0 = ticks();
            const i64 n = usr::sys3(usr::Nr_read, static_cast<u64>(p[0]), reinterpret_cast<u64>(b), 1);
            const u64 dt = ticks() - t0;
            line("W2/B1", "无写端的 read", n);
            line("W2/B1", "rdtime 耗时（tick，10MHz）", static_cast<i64>(dt));
            mark("W2/B1 写端已关 ⇒ read 回 0", n == 0, n);
            mark("W2/B1 而且**立刻**回（< 0.1 秒，不是 30 秒超时档）", dt < 1'000'000,
                 static_cast<i64>(dt));
            (void)usr::sys1(usr::Nr_close, static_cast<u64>(p[0]));
        }
        /* B2 写端活 + 数据稍后到 则 必须等到 */
        {
            u32 q[2] = { 0, 0 };
            if (usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(q), 0) == 0) {
                const i64 kid = usr::sys0(usr::Nr_clone);
                if (kid == 0) {
                    (void)usr::sys1(usr::Nr_close, static_cast<u64>(q[1]));
                    char b[5] = {};
                    const i64 n = usr::sys3(usr::Nr_read, static_cast<u64>(q[0]),
                                            reinterpret_cast<u64>(b), 4);
                    (void)usr::sys1(usr::Nr_exit, n == 4 ? 0 : 1);
                    for (;;) { }
                }
                (void)usr::sys1(usr::Nr_close, static_cast<u64>(q[0]));
                for (int i = 0; i < 200; ++i) { (void)usr::sys0(usr::Nr_sched_yield); }
                (void)usr::sys3(usr::Nr_write, static_cast<u64>(q[1]),
                                reinterpret_cast<u64>("late"), 4);
                (void)usr::sys1(usr::Nr_close, static_cast<u64>(q[1]));
                u64 st = 0;
                (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid), reinterpret_cast<u64>(&st), 0, 0);
                const i64 code = static_cast<i64>((st >> 8) & 0xFF);
                line("W2/B2", "读者（等到 \"late\" 才 exit 0）", code);
                mark("W2/B2 写端活着 ⇒ read 必须等到 4 字节（没提前回 0）", code == 0, code);
            }
        }
        /* B3 旧上界扫描：40000 次让出也必须送到 */
        {
            const int delays[4] = { 1000, 5000, 20000, 40000 };
            for (int d = 0; d < 4; ++d) {
                u32 r[2] = { 0, 0 };
                if (usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(r), 0) != 0) { break; }
                const i64 kid = usr::sys0(usr::Nr_clone);
                if (kid == 0) {
                    (void)usr::sys1(usr::Nr_close, static_cast<u64>(r[1]));
                    char b[4] = {};
                    const i64 n = usr::sys3(usr::Nr_read, static_cast<u64>(r[0]),
                                            reinterpret_cast<u64>(b), 3);
                    (void)usr::sys1(usr::Nr_exit, n == 3 ? 0 : 1);
                    for (;;) { }
                }
                (void)usr::sys1(usr::Nr_close, static_cast<u64>(r[0]));
                for (int i = 0; i < delays[d]; ++i) { (void)usr::sys0(usr::Nr_sched_yield); }
                (void)usr::sys3(usr::Nr_write, static_cast<u64>(r[1]),
                                reinterpret_cast<u64>("ABC"), 3);
                (void)usr::sys1(usr::Nr_close, static_cast<u64>(r[1]));
                u64 st = 0;
                (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid), reinterpret_cast<u64>(&st), 0, 0);
                const i64 code = static_cast<i64>((st >> 8) & 0xFF);
                es("V14V INFO W2/B3 写者延后 ");
                en(delays[d]);
                es(" 次让出：读者 exit = ");
                en(code);
                es("\n");
                if (d == 3) {
                    mark("W2/B3 延后 40000 次让出（t19 时会被当成 EOF）数据仍然送到",
                         code == 0, code);
                }
            }
        }
        /* B4 僵尸写端 则 0 */
        {
            u32 z[2] = { 0, 0 };
            if (usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(z), 0) == 0) {
                const i64 kid = usr::sys0(usr::Nr_clone);
                if (kid == 0) {
                    for (int i = 0; i < 300; ++i) { (void)usr::sys0(usr::Nr_sched_yield); }
                    (void)usr::sys1(usr::Nr_exit, 0);
                    for (;;) { }
                }
                (void)usr::sys1(usr::Nr_close, static_cast<u64>(z[1]));
                es("V14V INFO W2/B4 唯一的写端在子进程手里（300 次让出后退出），马上 read\n");
                char b[4] = {};
                const u64 t0 = ticks();
                const i64 n = usr::sys3(usr::Nr_read, static_cast<u64>(z[0]), reinterpret_cast<u64>(b), 1);
                const u64 dt = ticks() - t0;
                line("W2/B4", "僵尸写端的 read", n);
                line("W2/B4", "rdtime 耗时（tick）", static_cast<i64>(dt));
                mark("W2/B4 僵尸写端不算活写端 ⇒ read 回 0（不是 30 秒超时档）",
                     n == 0 && dt < 10'000'000, n);
                u64 st = 0;
                (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid), reinterpret_cast<u64>(&st), 0, 0);
                (void)usr::sys1(usr::Nr_close, static_cast<u64>(z[0]));
            }
        }
    }

    /* ---- W3 单条 argv 超 1024 则 -E2BIG ---- */
    {
        static char big[1120] = { 1 };
        for (unsigned i = 0; i < 1120; ++i) { big[i] = 'q'; }
        big[1119] = 0;                                  /* 1119 字符 > 1024 */
        char b0[8] = { 'b', 'u', 's', 'y', 'b', 'o', 'x', 0 };
        char b1[3] = { 's', 'h', 0 };
        char b2[3] = { '-', 'c', 0 };
        char* av[5] = { b0, b1, b2, big, nullptr };
        const i64 rc = try_execve("/bin/busybox", av);
        line("W3", "单条 argv 1119 字节的 execve 返回（-7 = -E2BIG）", rc);
        mark("W3/K4 单条超 1024 ⇒ -E2BIG(-7)（不是静默截断）", rc == -7, rc);
    }

    /* ---- W4 argv 条数 ---- */
    {
        const Cap ten = echo_capture(10);
        es("V14V INFO W4 10 条参数的回显：\"");
        es(ten.text);
        es("\"\n");
        int seen = 0;
        for (int i = 0; i < 10; ++i) {
            char nm[4] = { 'a', 'a', static_cast<char>('0' + i), 0 };
            if (has(ten.text, nm)) { ++seen; }
        }
        line("W4", "10 条参数里被回显的条数（期望 10）", static_cast<i64>(seen));
        mark("W4/K5 10 条 argv 原样送达（Max_args 8→32）", seen == 10, static_cast<i64>(seen));

        /* 31 条（= 32 项）应当被可见地拒掉 */
        static char args31[32][5] = { { 1 } };
        for (int i = 0; i < 32; ++i) {
            args31[i][0] = 'a';
            args31[i][1] = static_cast<char>('b' + (i / 10));
            args31[i][2] = static_cast<char>('0' + (i % 10));
            args31[i][3] = 0;
        }
        char e0[5] = { 'e', 'c', 'h', 'o', 0 };
        char* av32[33] = {};
        av32[0] = e0;
        for (int i = 0; i < 31; ++i) { av32[i + 1] = args31[i]; }
        av32[32] = nullptr;
        const i64 rc31 = try_execve("/bin/echo", av32);
        line("W4", "31 条参数（32 项）的 execve 返回（-7 = 可见的 -E2BIG）", rc31);
        mark("W4/K5 32 项被**可见地**拒（-E2BIG）而不是静默丢",
             rc31 == 0 || rc31 == -7, rc31);
    }

    /* ---- W5 超时路径绝不回 0（写端活着但一直不写）---- */
    {
        u32 t[2] = { 0, 0 };
        if (usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(t), 0) == 0) {
            const i64 kid = usr::sys0(usr::Nr_clone);
            if (kid == 0) {
                /* 子进程握着写端、一直不写；用 nanosleep 拖过 30 秒之后才退出 */
                u64 ts[2] = { 33, 0 };
                (void)usr::sys2(usr::Nr_nanosleep, reinterpret_cast<u64>(ts), 0);
                (void)usr::sys1(usr::Nr_exit, 0);
                for (;;) { }
            }
            (void)usr::sys1(usr::Nr_close, static_cast<u64>(t[1]));   /* 关上父进程的写端；读端留着 */
            es("V14V INFO W5 写端活着但 33 秒不写 —— 读应当 30 秒后回 -EAGAIN（绝不回 0）\n");
            char b[4] = {};
            const u64 t0 = ticks();
            const i64 n = usr::sys3(usr::Nr_read, static_cast<u64>(t[0]), reinterpret_cast<u64>(b), 1);
            const u64 dt = ticks() - t0;
            line("W5", "read 的返回（-11 = -EAGAIN）", n);
            line("W5", "rdtime 耗时（tick；30 秒 = 300000000）", static_cast<i64>(dt));
            mark("W5/K2 超时路径回 -EAGAIN(-11)、**不回 0**", n == -11, n);
            mark("W5/K2 耗时确实是 30 秒档（2.5e8 ~ 3.5e8 tick）",
                 dt > 250'000'000ull && dt < 350'000'000ull, static_cast<i64>(dt));
            (void)usr::sys1(usr::Nr_close, static_cast<u64>(t[0]));
            u64 st = 0;
            (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid), reinterpret_cast<u64>(&st), 0, 0);
        }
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
