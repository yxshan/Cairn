#include <kernel/sched/sched.hpp>

namespace kernel::sched {

namespace {

using lib::usize;

/* F4 的单一命名的所有者 */
constinit lib::u64   g_ticks    = 0;
constinit tcb::Id    g_idle     = tcb::No_id;
constinit tcb::Id    g_ents[Max_entities]{};
constinit usize      g_count    = 0;
constinit usize      g_cursor   = 0;
constinit bool       g_preempt  = false;
constinit usize      g_peak     = 0;      // ★ F7：批次内"在册执行体"的水位
constinit Switch_hook g_switch_hook = nullptr;

/* 执行体结束时的出口钩子 —— `tcb` 不认识 `sched`，所以由 `sched` 在创建时交给它。 */
void on_entity_exit() noexcept;

[[nodiscard]] bool is_ready(tcb::Id id) noexcept
{
    return tcb::state_of(id) == tcb::State::Ready;
}

/* 轮转：从游标往后找第一个就绪的执行体；找不到就回 idle。 */
[[nodiscard]] tcb::Id pick_next() noexcept
{
    if (g_count == 0) { return g_idle; }
    for (usize k = 1; k <= g_count; ++k) {
        const usize i = (g_cursor + k) % g_count;
        if (is_ready(g_ents[i])) { g_cursor = i; return g_ents[i]; }
    }
    return g_idle;
}

void switch_away_if_possible() noexcept
{
    const tcb::Id next = pick_next();
        if (next == tcb::current() || next == tcb::No_id) { return; }
    /* ★ 换执行体之前先让钩子把事情办了（当前实现：装回目标进程的地址空间）。
     *   这一句必须**任何**切换路径都走到 —— 包括 `yield`（父进程在 `wait4` 里让出后
     *   被恢复时**没有新的陷入**，只有这里能补救）。 */
    if (g_switch_hook != nullptr) { g_switch_hook(next); }
    tcb::switch_to(next);

    /* ★★ **这一行是在"被换回来"的那个执行体里执行的**（`tcb_switch` 的返回点，
     *    与上面的钩子同源）。此刻任何 `Dead` 执行体都确定**不在跑**，
     *    它的内核栈可以立刻归还。不归还的话每个子进程的内核栈会占到整批结束 ——
     *    帧池前沿每起一个子进程抬高 1 帧，下一个 `clone` 的 trap 栈地址跟着漂。 */
    for (usize i = 0; i < g_count; ++i) {
        if (tcb::state_of(g_ents[i]) == tcb::State::Dead) { tcb::release_stack(g_ents[i]); }
    }
}

/* 执行体结束：已被 `tcb` 的蹦床标记为 Dead，**在这里**切走。
 * （定义必须留在匿名命名空间内 —— 否则它就成了另一个实体，
 *   编译器报 "internal linkage but is not defined"。） */
void on_entity_exit() noexcept
{
    switch_away_if_possible();
    /* 切不走（没有别的可跑）也不该返回 —— 返回就会跑进蹦床的兜底循环 */
    for (;;) { asm volatile("wfi"); }
}

} // namespace

lib::usize reclaim_dead() noexcept
{
    const tcb::Id me = tcb::current();
    usize freed = 0;
    for (usize i = 0; i < g_count;) {
        const tcb::Id id = g_ents[i];
        /* 只碰**已经死掉**的：当前执行体当然不能动；idle 也不动（它是常驻的）。 */
        if (id != me && id != g_idle && tcb::state_of(id) == tcb::State::Dead) {
            tcb::destroy(id);
            g_ents[i] = g_ents[g_count - 1];       // 压实（顺序只影响公平性，不影响正确性）
            --g_count;
            g_ents[g_count] = tcb::No_id;
            if (g_cursor >= g_count) { g_cursor = 0; }
            ++freed;
        } else {
            ++i;
        }
    }
    return freed;
}

lib::usize entities_in_use() noexcept { return g_count; }
lib::usize entities_peak() noexcept { return g_peak; }

void init() noexcept
{
    if (g_idle != tcb::No_id) { return; }
    g_idle = tcb::adopt_current("idle");
}

lib::Optional<tcb::Id> spawn(tcb::Entry fn, const char* name) noexcept
{
    if (g_count >= Max_entities) { return lib::Optional<tcb::Id>{}; }
    const auto id = tcb::create(fn, &on_entity_exit, name);
    if (!id.has_value()) { return lib::Optional<tcb::Id>{}; }
    g_ents[g_count] = id.value();
    ++g_count;
    if (g_count > g_peak) { g_peak = g_count; }        // ★ F7 的水位
    return id;
}

void exit_current() noexcept
{
    tcb::mark_dead(tcb::current());
    switch_away_if_possible();
    /* 切不走也不返回 —— 返回就回到了已死执行体的上下文 */
    for (;;) { asm volatile("wfi"); }
}

void yield() noexcept { switch_away_if_possible(); }

bool run_all() noexcept
{
    for (;;) {
        const tcb::Id next = pick_next();
        if (next == tcb::current() || next == tcb::No_id) { break; }
        tcb::switch_to(next);
    }

    /* **先取结论，再回收** —— 回收会把状态重置成 `Unused`。 */
    const bool done = all_finished();
    for (usize i = 0; i < g_count; ++i) { tcb::destroy(g_ents[i]); }
    g_count = 0;
    g_cursor = 0;
    return done;
}

void on_tick() noexcept
{
    ++g_ticks;
    if (g_preempt) { switch_away_if_possible(); }
}

lib::u64 ticks() noexcept { return g_ticks; }

bool register_switch_hook(Switch_hook fn) noexcept
{
    if (fn == nullptr || g_switch_hook != nullptr) { return false; }
    g_switch_hook = fn;
    return true;
}

void set_preempt(bool on) noexcept { g_preempt = on; }
bool preempt_enabled() noexcept { return g_preempt; }

lib::u64 switches() noexcept { return tcb::stack_switches(); }

bool all_finished() noexcept
{
    for (usize i = 0; i < g_count; ++i) {
        if (tcb::state_of(g_ents[i]) != tcb::State::Dead) { return false; }
    }
    return true;
}

lib::usize entity_count() noexcept { return g_count; }

} // namespace kernel::sched