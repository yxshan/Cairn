#include <kernel/sched/sched.hpp>

/**
 * @brief 调度器：就绪执行体的轮转选择、上下文切换的时机、死亡执行体的回收。
 *
 * @resp    维护在册执行体表与轮转游标，决定下一个该跑的实体，
 *          在切换前调用注册好的切换钩子，并在安全时机回收已死实体的内核栈。
 * @nonresp 不实现上下文切换本身的寄存器保存（那是 tcb 与它的汇编例程），
 *          不认识进程、地址空间与 fd 表 —— 它只看「谁就绪」；
 *          不做优先级与实时性（v1 是纯轮转）。
 * @onfail  没有失败路径可以返回：选不到就绪实体时回 idle，
 *          上限（执行体数到顶）在 spawn 处返回空 Optional，由调用方决定怎么办。
 *
 * @invariant 在册表里的实体一旦进入 Dead 就不再有执行的资格；
 *            回收只能在「确定它不在跑」的时刻做，本文件把那个时刻定在切换回来之后。
 * @invariant 切换钩子必须在任何切换路径上都被调用 —— 包括主动让出，
 *            因为被恢复的执行体可能没有新的陷入，只有钩子能补救它的地址空间。
 * @see ADR-0019
 */

namespace kernel::sched {

namespace {

using lib::usize;

//  单一命名的所有者：调度状态只能经本文件的接口改动。
// 全部 constinit，因此引导期任何时刻读到的都是确定的初值。
constinit lib::u64   g_ticks    = 0;
constinit tcb::Id    g_idle     = tcb::No_id;
constinit tcb::Id    g_ents[Max_entities]{};
constinit usize      g_count    = 0;
constinit usize      g_cursor   = 0;
constinit bool       g_preempt  = false;
constinit usize      g_peak     = 0;      // 批次内「在册执行体」的水位
constinit Switch_hook g_switch_hook = nullptr;

//  执行体结束时的出口钩子 —— tcb 不认识 sched，所以由 sched 在创建时交给它。
// 方向是「sched 依赖 tcb」单向，反过来会让 tcb 认识调度器。
void on_entity_exit() noexcept;

[[nodiscard]] bool is_ready(tcb::Id id) noexcept
{
    return tcb::state_of(id) == tcb::State::Ready;
}

//  轮转：从游标往后找第一个就绪的执行体；找不到就回 idle。
// 从游标的后一位开始扫（k = 1 而不是 0）：否则刚让出的执行体会立刻被再次选中。
[[nodiscard]] tcb::Id pick_next() noexcept
{
    if (g_count == 0) { return g_idle; }
    for (usize k = 1; k <= g_count; ++k) {
        const usize i = (g_cursor + k) % g_count;
        if (is_ready(g_ents[i])) { g_cursor = i; return g_ents[i]; }
    }
    return g_idle;
}

bool has_ready() noexcept
{
    for (usize i = 0; i < g_count; ++i) {
        if (is_ready(g_ents[i])) { return true; }
    }
    return false;
}

void switch_away_if_possible() noexcept
{
    const tcb::Id next = pick_next();
        if (next == tcb::current() || next == tcb::No_id) { return; }
    //  换执行体之前先让钩子把事情办了（当前实现：装回目标进程的地址空间）。
    // 这一句必须任何切换路径都走到 —— 包括主动让出（`yield`）：父进程在 `wait4`
    // 里等子进程时让出，
    // 被恢复时没有新的陷入，只有这里能补救。
    if (g_switch_hook != nullptr) { g_switch_hook(next); }
    tcb::switch_to(next);

    //  这一行是在「被换回来」的那个执行体里执行的（tcb_switch 的返回点，
    // 与上面的钩子同源）。此刻任何 Dead 执行体都确定不在跑，
    // 它的内核栈可以立刻归还。不归还的话每个子进程的内核栈会占到整批结束 ——
    // 帧池前沿每起一个子进程抬高 1 帧，下一个 clone 的 trap 栈地址跟着漂。
    for (usize i = 0; i < g_count; ++i) {
        if (tcb::state_of(g_ents[i]) == tcb::State::Dead) { tcb::release_stack(g_ents[i]); }
    }
}

//  执行体结束：已被 tcb 的蹦床标记为 Dead，在这里切走。
// （定义必须留在匿名命名空间内 —— 否则它就成了另一个实体，
// 编译器报「internal linkage but is not defined」。）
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
        /* 只碰已经死掉的：当前执行体当然不能动；idle 也不动（它是常驻的）。 */
        if (id != me && id != g_idle && tcb::state_of(id) == tcb::State::Dead) {
            forget_wait(id);
            tcb::destroy(id);
            // 用末尾元素填补空位（压实）。顺序只影响公平性，不影响正确性。
            g_ents[i] = g_ents[g_count - 1];
            --g_count;
            g_ents[g_count] = tcb::No_id;
            // 表变短之后游标可能越界，必须收回范围内。
            if (g_cursor >= g_count) { g_cursor = 0; }
            ++freed;
        } else {
            ++i;   // 没删元素就不要前进：填补进来的那个元素还没被检查过
        }
    }
    return freed;
}

tcb::Id idle_id() noexcept { return g_idle; }

lib::usize entities_in_use() noexcept { return g_count; }
lib::usize entities_peak() noexcept { return g_peak; }

//  引导时把当前正在执行的这个上下文收养成 idle。
// 只做一次：重复收养会让同一上下文在表里出现两次，选到它就可能切换到自己。
void init() noexcept
{
    if (g_idle != tcb::No_id) { return; }
    g_idle = tcb::adopt_current("idle");
}

lib::Optional<tcb::Id> spawn(tcb::Entry fn, const char* name) noexcept
{
    // 上限先查：表满了就不去创建，否则会在 tcb 里造出一个登记不上的执行体。
    if (g_count >= Max_entities) { return lib::Optional<tcb::Id>{}; }
    //  出口钩子在这里交给 tcb：让 tcb 在实体结束时能回到调度器，
    // 同时保持「tcb 不认识 sched」这条依赖方向。
    const auto id = tcb::create(fn, &on_entity_exit, name);
    if (!id.has_value()) { return lib::Optional<tcb::Id>{}; }
    g_ents[g_count] = id.value();
    ++g_count;
    // 水位只增不减：它记录的是本批次曾经同时在册的峰值。
    if (g_count > g_peak) { g_peak = g_count; }
    return id;
}

void exit_current() noexcept
{
    // 先标记死亡再切走：顺序反了会让下一个选中的仍是自己。
    forget_wait(tcb::current());
    tcb::mark_dead(tcb::current());
    switch_away_if_possible();
    /* 切不走也不返回 —— 返回就回到了已死执行体的上下文 */
    for (;;) { asm volatile("wfi"); }
}

void yield() noexcept { switch_away_if_possible(); }

bool run_all() noexcept
{
    while (!all_finished()) {
        switch_away_if_possible();
        if (!all_finished() && !has_ready()) { idle_wait(); }
    }

    //  先取结论，再回收 —— 回收会把状态重置成 `Unused`，
    // 到那时已经无法判断「是不是都跑完了」。
    const bool done = all_finished();
    for (usize i = 0; i < g_count; ++i) { forget_wait(g_ents[i]); tcb::destroy(g_ents[i]); }
    g_count = 0;
    g_cursor = 0;
    return done;
}

/* 时间片到达。只在开启抢占时切换：引导期的关键区不能被打断。 */
void on_tick() noexcept
{
    ++g_ticks;
    expire_waits();
    if (g_preempt) { switch_away_if_possible(); }
}

lib::u64 ticks() noexcept { return g_ticks; }

//  注册切换钩子。只允许注册一次：多个钩子会互相覆盖，
// 而「切换前必须做的事」只能有一份。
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