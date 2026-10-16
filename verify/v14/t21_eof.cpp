/**
 * @brief 复核探针：只测"写端已关则立刻回 0"这一条判据的判别力（EOF 三形状里的第 1 条）。
 * 放在最前面，且只做两件事，这样即使被变异的内核会把 shell 卡死（M-B 实测：
 * 忽略"写端已关"之后 busybox 的 $( ) 会反复 30 秒超时、整个窗口被吃光），
 * 本探针也能在窗口内跑完、给出干净的红/绿：
 *   E1 写端已关（同一个进程里关掉）则 read 必须立刻回 0
 *   E2 唯一的写端在僵尸进程里 则 read 必须回 0（僵尸写端不算活写端）
 * ⚠️ 用户程序不能有 .bss。
 *
 * @resp    只测"写端已关则立刻回 0"这一条判据的判别力（EOF 三形状的第 1 条：写端关掉、写端在僵尸进程里）。
 * @nonresp 不做别的判据，也不依赖 shell —— 这样即使内核被变异到把 shell 卡死，本探针仍能在窗口内给出红绿。
 * @onfail  读到 0 之外的值（挂住或错误）即判否，并把返回码与耗时一起打出来。
 */

#include "probe.hpp"

using namespace v14v;

namespace {

[[nodiscard]] u64 ticks() noexcept
{
    u64 t = 0;
    asm volatile("rdtime %0" : "=r"(t));
    return t;
}

void show(const char* tag, const char* what, i64 v) noexcept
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
    begin("探针 T21-EOF：写端已关 / 僵尸写端 ⇒ 立刻 0（判别力专测）");

    // E1：写端已关。构造要点是"把写端关掉再读"，于是唯一可能的结论就是 EOF；
    // 日志里先打一行"马上 read"，这样若内核在变异后真的卡住，日志停在哪里是可读的。
    {
        u32 p[2] = { 0, 0 };
        if (usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(p), 0) == 0) {
            (void)usr::sys1(usr::Nr_close, static_cast<u64>(p[1]));
            es("V14V INFO E1 写端已关，马上 read（若卡住，本行之后只剩超时日志）\n");
            char b[4] = {};
            const u64 t0 = ticks();
            const i64 n = usr::sys3(usr::Nr_read, static_cast<u64>(p[0]), reinterpret_cast<u64>(b), 1);
            const u64 dt = ticks() - t0;
            show("E1", "read 返回", n);
            show("E1", "rdtime 耗时（tick）", static_cast<i64>(dt));
            mark("E1 写端已关 ⇒ read 回 0", n == 0, n);
            // 耗时也要判：回 0 但花了 30 秒，说明那是超时档而不是 EOF ——
            // 两者在返回值上一样，在被用作管道 EOF 判据时行为完全不同。
            mark("E1 而且是**立刻**（< 0.1 秒，不是 30 秒超时档）", dt < 1'000'000, static_cast<i64>(dt));
            (void)usr::sys1(usr::Nr_close, static_cast<u64>(p[0]));
        }
    }

    // E2：唯一的写端在子进程手里，而子进程退出后变成僵尸。
    // 这一格验的是"僵尸写端不算活写端"：父进程必须回 0，而不是一直等到 30 秒超时。
    // 子进程先让出 300 次再退出，是为了让父进程有机会在它活着的时候就关掉自己的写端副本。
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
            es("V14V INFO E2 唯一的写端在子进程手里（300 次让出后退出），马上 read\n");
            char b[4] = {};
            const u64 t0 = ticks();
            const i64 n = usr::sys3(usr::Nr_read, static_cast<u64>(z[0]), reinterpret_cast<u64>(b), 1);
            const u64 dt = ticks() - t0;
            show("E2", "read 返回", n);
            show("E2", "rdtime 耗时（tick）", static_cast<i64>(dt));
            mark("E2 僵尸写端不算活写端 ⇒ read 回 0", n == 0, n);
            mark("E2 而且不是 30 秒超时档（< 1 秒）", dt < 10'000'000, static_cast<i64>(dt));
            u64 st = 0;
            (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid), reinterpret_cast<u64>(&st), 0, 0);
            (void)usr::sys1(usr::Nr_close, static_cast<u64>(z[0]));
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
