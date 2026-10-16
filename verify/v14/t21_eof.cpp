/* ★ t21（verifier）：只测"写端已关 ⇒ 立刻 0"这一条判据的**判别力**（K3 的第 1/3 条）。
 * 放在最前面，且只做两件事，这样即使被变异的内核会把 shell 卡死（M-B 实测：
 * 忽略"写端已关"之后 busybox 的 $( ) 会反复 30 秒超时、整个窗口被吃光），
 * 本探针也能在窗口内跑完、给出干净的红/绿：
 *   E1 写端已关（同一个进程里关掉）⇒ read 必须**立刻**回 0
 *   E2 唯一的写端在**僵尸**进程里 ⇒ read 必须回 0（僵尸写端不算活写端）
 * ⚠️ 用户程序不能有 .bss。 */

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

extern "C" void _start(long argc, char** argv) noexcept
{
    (void)argc;
    (void)argv;
    begin("探针 T21-EOF：写端已关 / 僵尸写端 ⇒ 立刻 0（判别力专测）");

    /* E1：写端已关 */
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
            mark("E1 而且是**立刻**（< 0.1 秒，不是 30 秒超时档）", dt < 1'000'000, static_cast<i64>(dt));
            (void)usr::sys1(usr::Nr_close, static_cast<u64>(p[0]));
        }
    }

    /* E2：僵尸写端 */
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
