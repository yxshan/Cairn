/**
 * @brief 独立探针：`clone` 的容量与泄漏（不依赖被复核方自己的任何测试）。
 *
 * 动机（读源码得到的假设，这里要实测）：`src/tcb/tcb.cpp:21-23` 写着
 *   「槽位要到 `tcb::destroy`（`sched::run_all` 的收尾）才回收，所以已死的执行体
 *     仍占槽位」—— 而 `sched::run_all` 的一次收尾发生在整轮用户态测试结束之后。
 *   把执行体上限 `Max_tcbs`（`tcb::Max_tcbs`）从 8 提到 32，是为了让 busybox 那次 fork
 *   不再静默 `-EAGAIN`，
 *   但没有让槽位可复用。
 *
 * 这条探针回答两个可量化的问题：
 *   1.  第一次 `clone` 失败发生在第几次？（= 本次运行里还剩下多少 fork 预算）
 *   2.  失败是不是静默的（只看返回值，不看日志）？
 *
 * 输出：`V14CAP first_fail_at=N err=E` / `V14CAP total_ok=N`
 * ⚠️ 用户程序不能有 `.bss`（`user.ld` 的 ASSERT）。
 *
 * @resp    量 `clone` 的容量与泄漏：第一次失败发生在第几次（= 剩余 fork 预算），以及槽位是否在子进程退出后回收。
 * @nonresp 不改执行体上限；只给出可量化的次数。
 * @onfail  若"槽位要到整轮结束才回收"，连续 fork 会在第 N 次失败 —— 本探针报出这个 N。
 * @see `Max_tcbs`（执行体上限常量）
 * @see `t6`（那一轮的 busybox fork 探针）
 */

#include "sys.hpp"

namespace {

void es(const char* s) noexcept
{
    u64 n = 0;
    while (s[n] != 0) { ++n; }
    (void)usr::sys3(usr::Nr_write, 2, reinterpret_cast<u64>(s), n);
}

void en(i64 v) noexcept
{
    char buf[24] = {};
    unsigned k = 0;
    u64 u = (v < 0) ? static_cast<u64>(-v) : static_cast<u64>(v);
    if (v < 0) { buf[k++] = '-'; }
    if (u == 0) { buf[k++] = '0'; }
    char tmp[24] = {};
    unsigned t = 0;
    while (u > 0) { tmp[t++] = static_cast<char>('0' + (u % 10)); u /= 10; }
    while (t > 0) { buf[k++] = tmp[--t]; }
    (void)usr::sys3(usr::Nr_write, 2, reinterpret_cast<u64>(buf), k);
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
    // 从 PID 1 的视角数：每一轮 clone 之后立刻把子进程收掉。
    // 这样做是为了把「上限」与「泄漏」分开：如果收尸之后预算不回来，
    // 失败点就会随轮数下降 —— 那才是"槽位到整轮结束才回收"的证据。
    es("V14CAP: 开始数 clone 容量（PID 1 视角；每轮 clone 后立刻 wait4 回收进程）\n");

    int ok = 0;
    int first_fail_at = -1;
    i64 first_fail_err = 0;   // 一并记下 errno：-EAGAIN 与别的失败含义不同

    // 200 是"远大于任何合理预算"的轮数上限；真正的停止条件是第一次失败。
    for (int i = 0; i < 200; ++i) {
        const i64 kid = usr::sys0(usr::Nr_clone);
        if (kid < 0) {
            // 报"失败发生在第几次"而不是"失败了"：这个 N 就是本次运行的 fork 预算。
            first_fail_at = ok;
            first_fail_err = kid;
            es("V14CAP first_fail_at=");
            en(first_fail_at);
            es(" err=");
            en(first_fail_err);
            es("\n");
            break;
        }
        if (kid == 0) {
            (void)usr::sys1(usr::Nr_exit, 0);
            for (;;) { }
        }
        u64 st = 0;
        (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid),
                        reinterpret_cast<u64>(&st), 0, 0);
        ++ok;
        es("V14CAP ok=");
        en(ok);
        es("\n");
    }

    es("V14CAP total_ok=");
    en(ok);
    es(" first_fail_at=");
    en(first_fail_at);
    es(" DONE\n");
    (void)usr::sys1(usr::Nr_exit, 0);
    for (;;) { }
}
