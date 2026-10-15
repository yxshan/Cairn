#ifndef KERNEL_SCHED_SCHED_HPP
#define KERNEL_SCHED_SCHED_HPP

/* sched：调度（S3.1）。方向 **`sched → tcb`**（S3.2 刻意收紧：`tcb ✗ sched`）。
 *
 * 本模块**不认识 `arch`** —— 时钟钩子由组合根（`syscall`）挂上来（ADR-0017 §2）。*/

#include <kernel/lib/core_optional.hpp>
#include <kernel/lib/types.hpp>
#include <kernel/tcb/tcb.hpp>

namespace kernel::sched {

inline constexpr lib::usize Max_entities = 16;   // ★ P0-3：8（含 idle）装不下 `a|b|c` + shell + init

/* 把**当前上下文**登记为 idle（引导流程本身就是一个执行体）。
 * 必须在任何 `spawn` 之前调用一次。 */
void init() noexcept;

/* 新建一个执行体（就绪态）。 */
[[nodiscard]] lib::Optional<tcb::Id> spawn(tcb::Entry fn, const char* name) noexcept;

/* 当前执行体结束（系统调用 `exit`）。**不返回。** */
void exit_current() noexcept;

/* 主动让出：切给下一个就绪者（没有别的就切回 idle）。 */
void yield() noexcept;

/* ★ F7（t8）：**回收已死的执行体槽位**。
 *
 * 背景：`tcb` 的槽位要到 `run_all` 收尾才释放，而 `sched::spawn` 的上限
 * （`Max_entities`）是**整批**的 ⇒ 一个批次里 fork 超过上限就开始失败
 * （t8 实测：`/init` 批次已用 11/16，容量探针在第 15 次 clone 卡住）。
 * `wait4` 成功收尸之后调用它：此刻"已经有人死了"，把 `Dead` 且**不是当前执行体**
 * 的记录 `tcb::destroy` 掉并压实 `g_ents` ⇒ 槽位立刻可复用。
 * 返回回收了几个。 */
[[nodiscard]] lib::usize reclaim_dead() noexcept;

/* 在册执行体数（水位观测用）。 */
[[nodiscard]] lib::usize entities_in_use() noexcept;
[[nodiscard]] lib::usize entities_peak() noexcept;

/* 在 idle 上下文里依次跑完所有执行体，然后回收它们。
 * **返回"是否全部结束"** —— 因为回收之后状态已重置，
 * 调用方再问 `all_finished()` 就太晚了（M0-9 实测的顺序错）。 */
[[nodiscard]] bool run_all() noexcept;

/* **切换钩子**：每次要换执行体之前调用。
 * `sched` 知道"要切换了"，但**不知道**那对地址空间意味着什么 ——
 * 那是 `syscall`/`proc` 的事，所以做成钩子（和时钟钩子同一个模式）。 */
/* 参数是**要切给谁** —— 钩子运行时 `tcb::current()` 还是旧的那个，
 * 所以必须把目标显式传进来（V10 实测：不传就装成了旧进程的地址空间）。 */
using Switch_hook = void (*)(tcb::Id next);
[[nodiscard]] bool register_switch_hook(Switch_hook fn) noexcept;

/* 时钟钩子（V5 挂上来的）。 */
void on_tick() noexcept;
[[nodiscard]] lib::u64 ticks() noexcept;

/* **抢占开关**：打开后 `on_tick` 会主动让出。
 * 默认关 —— 先验协作式切换（`yield`），再验抢占，出问题时能分清是哪一层。 */
void set_preempt(bool on) noexcept;
[[nodiscard]] bool preempt_enabled() noexcept;

[[nodiscard]] lib::u64 switches() noexcept;
[[nodiscard]] bool all_finished() noexcept;
[[nodiscard]] lib::usize entity_count() noexcept;

} // namespace kernel::sched

#endif
