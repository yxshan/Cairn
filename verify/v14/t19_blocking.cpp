/**
 * @brief 复核探针：通道读的阻塞语义边界 —— 三条判据 + 一条压力。
 *   B1 没有任何写端（写端已关）则 read 必须立刻回 0（EOF，不是挂住、也不是错误）
 *   B2 写端活着、数据稍后才来 则 read 必须等到数据（证明它真的在阻塞，而不是提前 EOF）
 *   B3 慢写者（父进程先 yield 30000 次才写）则 读者拿到数据，还是被 20000 次上界提前判 EOF？
 *   B4 写端在僵尸进程手里（子进程退出后它的 fd 表按注释"等于关了"）则 read 必须回 0
 * ⚠️ 用户程序不能有 .bss。
 *
 * @resp    判定通道读的阻塞语义边界：写端已关必须立刻 0、数据稍后到必须等到、写端在僵尸进程里必须算已关，以及慢写者的压力格。
 * @nonresp 不改上界常量；只观测 B1–B4 四格的实际结果。
 * @onfail  把数据当成 EOF 丢掉（提前回 0）必须被本探针抓到 —— 那正是慢生产者丢数据的那条路径。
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
    begin("探针 T19-BLOCKING：阻塞读的边界");

    // B1：没有任何写端。构造要点是「先把写端关掉再造读者」，于是唯一正确结论就是 EOF；
    // 日志里先打一行「马上做 read」，这样若内核把 read 挂住，日志停在哪里是可读的。
    {
        u32 p[2] = { 0, 0 };
        if (usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(p), 0) != 0) { mark("B1 pipe2", false, 0); }
        else {
            (void)usr::sys1(usr::Nr_close, static_cast<u64>(p[1]));      // 唯一的写端关掉
            es("V14V INFO B1 准备就绪（写端已关），马上做 read —— 若挂住，日志就停在这一行\n");
            char b[4] = {};
            const u64 t0 = 0; (void)t0;
            const i64 n = usr::sys3(usr::Nr_read, static_cast<u64>(p[0]), reinterpret_cast<u64>(b), 1);
            line("B1", "无写端的 read 返回", n);
            mark("B1 无写端 ⇒ read 立刻回 0（EOF，不挂住）", n == 0, n);
            (void)usr::sys1(usr::Nr_close, static_cast<u64>(p[0]));
        }
    }

    // B2：写端活着、数据稍后才来。这一格才是「阻塞语义」的正向证据：
    // 若实现把「暂时没数据」当成 EOF（回 0），读者会立刻拿到 0 并报错，与 B1 的结论无法区分。
    {
        u32 p[2] = { 0, 0 };
        if (usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(p), 0) != 0) { mark("B2 pipe2", false, 0); }
        else {
            const i64 kid = usr::sys0(usr::Nr_clone);
            if (kid == 0) {
                (void)usr::sys1(usr::Nr_close, static_cast<u64>(p[1]));   // 子进程 = 读者
                char b[4] = {};
                const i64 n = usr::sys3(usr::Nr_read, static_cast<u64>(p[0]),
                                        reinterpret_cast<u64>(b), 2);
                es("V14V INFO B2 读者（子进程）拿到 ");
                en(n);
                es(" 字节：\"");
                for (i64 i = 0; i < n && i < 2; ++i) { const char c[2] = { b[i], 0 }; es(c); }
                es("\"\n");
                (void)usr::sys1(usr::Nr_exit, n == 2 ? 0 : 1);
                for (;;) { }
            }
            (void)usr::sys1(usr::Nr_close, static_cast<u64>(p[0]));
            for (int i = 0; i < 50; ++i) { (void)usr::sys0(usr::Nr_sched_yield); }   // 让读者先进入阻塞
            (void)usr::sys3(usr::Nr_write, static_cast<u64>(p[1]),
                            reinterpret_cast<u64>("OK"), 2);
            (void)usr::sys1(usr::Nr_close, static_cast<u64>(p[1]));
            u64 st = 0;
            (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid), reinterpret_cast<u64>(&st), 0, 0);
            const i64 code = static_cast<i64>((st >> 8) & 0xFF);
            line("B2", "读者子进程 exit", code);
            mark("B2 写端活着 ⇒ 阻塞等到数据（2 字节）", code == 0, code);
        }
    }

    // B3：慢写者 —— 扫出「上界」在哪一格咬人。
    // 判据的设计要点：不是只测一个延后量，而是扫一串（1000/5000/20000/40000）——
    // 只测一格「数据送到了」证明不了上界不存在；扫出拐点才能说明上界是被移走还是被搬远。
    {
        const int delays[4] = { 1000, 5000, 20000, 40000 };
        for (int d = 0; d < 4; ++d) {
            u32 p[2] = { 0, 0 };
            if (usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(p), 0) != 0) { break; }
            const i64 kid = usr::sys0(usr::Nr_clone);
            if (kid == 0) {
                (void)usr::sys1(usr::Nr_close, static_cast<u64>(p[1]));
                char b[4] = {};
                const i64 n = usr::sys3(usr::Nr_read, static_cast<u64>(p[0]),
                                        reinterpret_cast<u64>(b), 3);
                (void)usr::sys1(usr::Nr_exit, n == 3 ? 0 : 1);
                for (;;) { }
            }
            (void)usr::sys1(usr::Nr_close, static_cast<u64>(p[0]));
            for (int i = 0; i < delays[d]; ++i) { (void)usr::sys0(usr::Nr_sched_yield); }
            (void)usr::sys3(usr::Nr_write, static_cast<u64>(p[1]),
                            reinterpret_cast<u64>("ABC"), 3);
            (void)usr::sys1(usr::Nr_close, static_cast<u64>(p[1]));
            u64 st = 0;
            (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid), reinterpret_cast<u64>(&st), 0, 0);
            const i64 code = static_cast<i64>((st >> 8) & 0xFF);
            es("V14V INFO B3 写者延后 ");
            en(delays[d]);
            es(" 次 yield：读者 exit = ");
            en(code);
            es(code == 0 ? "（拿到数据）" : "（**被提前判 EOF**）");
            es("\n");
            if (d == 0) {
                mark("B3 延后 1000 次 yield 之后数据仍然送到（阻塞语义成立）", code == 0, code);
            }
            if (d == 3) {
                mark("B3 延后 40000 次 yield 之后数据仍然送到（上界不咬人）", code == 0, code);
            }
        }
    }

    // B4：写端在僵尸进程手里。这一格防的是把僵尸写端当成活写端：
    // 那样读者在拿到 EOF 之后还会继续等（或反之，把活写端当成关掉的而提前丢数据）。
    {
        u32 p[2] = { 0, 0 };
        if (usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(p), 0) != 0) { mark("B4 pipe2", false, 0); }
        else {
            const i64 kid = usr::sys0(usr::Nr_clone);
            if (kid == 0) {
                for (int i = 0; i < 300; ++i) { (void)usr::sys0(usr::Nr_sched_yield); }
                (void)usr::sys1(usr::Nr_exit, 0);          // 退出但不显式关写端
                for (;;) { }
            }
            (void)usr::sys1(usr::Nr_close, static_cast<u64>(p[1]));   // 只关写端；读端留着
            es("V14V INFO B4 唯一的写端在子进程手里（它 300 次 yield 后退出），马上 read\n");
            u64 t0 = 0;
            asm volatile("rdtime %0" : "=r"(t0));
            char b[4] = {};
            const i64 n = usr::sys3(usr::Nr_read, static_cast<u64>(p[0]), reinterpret_cast<u64>(b), 1);
            u64 t1 = 0;
            asm volatile("rdtime %0" : "=r"(t1));
            line("B4", "僵尸写端的 read 返回", n);
            line("B4", "rdtime 差值（10MHz tick；小 = 走的是\"没有活写端\"路径）",
                 static_cast<i64>(t1 - t0));
            mark("B4 僵尸的写端不算活写端 ⇒ read 回 0", n == 0, n);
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
