#ifndef KERNEL_SCHED_SCHED_HPP
#define KERNEL_SCHED_SCHED_HPP

/**
 * @brief sched：执行体的调度（就绪队列、抢占、切换钩子与时钟驱动）。
 *
 * @resp    登记 idle、创建执行体、按就绪队列切换、在 idle 上下文里跑完整批并回收、
 *          以及抢占开关与统计计数。
 * @nonresp 不认识 `arch`：时钟钩子由组合根（`syscall`）挂上来；也不认识地址空间
 *          —— "切换时该换哪张页表"是 `syscall`/`proc` 的事，所以做成切换钩子
 *          （参见 ADR-0017 §2）。
 * @onfail  创建失败返回空 Optional（槽位用完）；没有别的就绪者时切回 idle 而不是报错。
 *
 * @note 依赖方向是 `sched` 指向 `tcb`，反方向被刻意禁止（参见 S3.2）——
 *       所以"执行体结束时让出"必须经 `tcb` 的退出钩子回到本模块。
 */

#include <kernel/lib/core_optional.hpp>
#include <kernel/lib/types.hpp>
#include <kernel/tcb/tcb.hpp>

namespace kernel::sched {

inline constexpr lib::usize Max_entities = 16;   // 8（含 idle）装不下 `a|b|c` + shell + init（参见 P0-3）

/** @brief 把当前上下文登记为 idle（引导流程本身就是一个执行体）。
 * 必须在任何 `spawn` 之前调用一次：没有 current 就没有"从哪里保存"可言。 */
void init() noexcept;
/** @brief 常驻 idle 身份；不得登记对象等待。 */
[[nodiscard]] tcb::Id idle_id() noexcept;

/**
 * @brief 新建一个执行体（就绪态）。
 * @param[in] fn   入口函数。
 * @param[in] name 诊断用名字（不参与调度）。
 * @return 成功返回新执行体的 id；槽位用完返回空 Optional。
 * @post 执行体处于 Ready，等到被切上 CPU 时进入 `fn`。
 */
[[nodiscard]] lib::Optional<tcb::Id> spawn(tcb::Entry fn, const char* name) noexcept;

/**
 * @brief 当前执行体结束（系统调用 `exit` 的落点）。不返回。
 * @post 该执行体被标记为已死并切走；接着谁跑由调度决定。
 */
void exit_current() noexcept;

/** @brief 主动让出：切给下一个就绪者（没有别的就切回 idle）。
 * 这是协作式切换的入口；抢占是另一条路径（见 `set_preempt`）。 */
void yield() noexcept;

/**
 * @brief 回收已死的执行体槽位（参见 F7；阻塞点来自 t8 的实测）。
 * @return 本次真正回收掉的记录数。
 * @pre   当前执行体不在被回收之列：正在跑的栈帧不能还给 `vm`。
 * @note 背景：`tcb` 的槽位原本要到 `run_all` 收尾才释放，而 `sched::spawn` 的上限
 *       （`Max_entities`）是整批的，于是同批里 fork 超过上限就开始失败
 *       （`/init` 批次已用 11/16，容量探针在第 15 次 clone 卡住 —— 参见 t8 实测）。
 *       成功收尸之后调用它（`wait4` 的收尸路径，参见 S5.3）：此刻"已经有人死了"，
 *       把 `Dead` 且不是当前执行体
 *       的记录 `tcb::destroy` 掉并压实 `g_ents`，槽位立刻可复用。
 */
[[nodiscard]] lib::usize reclaim_dead() noexcept;

/** @brief 在册执行体数（水位观测用）：in_use 是当前值，peak 是历史最高。 */
[[nodiscard]] lib::usize entities_in_use() noexcept;
[[nodiscard]] lib::usize entities_peak() noexcept;

/**
 * @brief 在 idle 上下文里依次跑完所有执行体，然后回收它们。
 * @return 是否全部结束。
 * @note 返回值是必需的：回收之后状态已经重置，调用方事后再问 `all_finished()`
 *       就太晚了（M0-9 实测的顺序错就是撞在这上面）。
 */
[[nodiscard]] bool run_all() noexcept;

/**
 * @brief 切换钩子：每次要换执行体之前调用。
 *
 * @note `sched` 知道"要切换了"，但不知道那对地址空间意味着什么 —— 那是
 *       `syscall`/`proc` 的事，所以做成钩子（与时钟钩子同一个模式）。
 * @note 参数是"要切给谁"：钩子运行时 `tcb::current()` 还是旧的那个，所以必须把目标
 *       显式传进来（不传就会装成旧进程的地址空间 —— 参见 V10 实测）。
 */
using Switch_hook = void (*)(tcb::Id next);
[[nodiscard]] bool register_switch_hook(Switch_hook fn) noexcept;

/** @brief 单 hart 等待协议（参见 ADR-0030）；下列操作要求 SIE=0，无内部锁。
 * 调用者先读 event_epoch，再检查条件，再 wait；醒来必须重查条件及权限。
 * key 不授权访问；调用者保有对象引用直到返回。等待不持有用户指针。
 */
enum class Wait_kind : lib::u8 { Channel, Io, Process, Timer, Console };
struct Wait_key { Wait_kind kind = Wait_kind::Timer; lib::u64 object = 0; };
enum class Wait_result : lib::u8 { Event, Timeout, Interrupted, Unavailable };
inline constexpr lib::u64 No_deadline = ~0ull;
using Clock_hook = lib::u64 (*)();
using Idle_hook = void (*)();
/** @brief 一次性注入同源单调时钟与 idle 等中断；不消费调用方资源。 */
[[nodiscard]] bool register_wait_hooks(Clock_hook clock, Idle_hook idle) noexcept;
[[nodiscard]] lib::u64 event_epoch() noexcept;
/** @brief 一执行体最多一份等待；无钩子、idle 或记录满返回 Unavailable。 */
[[nodiscard]] Wait_result wait(Wait_key key, lib::u64 observed, lib::u64 deadline) noexcept;
/** @brief Channel 事件也广播给 Io 订阅者；通知前必须完成对象状态更新。 */
void notify(Wait_key key) noexcept;
void interrupt(tcb::Id id) noexcept;
/** @brief 退出/回收移除记录；不唤醒已死执行体。 */
void forget_wait(tcb::Id id) noexcept;
/** @brief 时钟路径及 idle 路径；由调度器内部调用，不改变抢占开关。 */
void expire_waits() noexcept;
void idle_wait() noexcept;
struct Wait_stats {
    lib::u64 parks = 0, events = 0, timeouts = 0, interrupts = 0;
    lib::usize active = 0;
};
[[nodiscard]] Wait_stats wait_stats() noexcept;

/* 时钟钩子（参见 V5）。 */
void on_tick() noexcept;
[[nodiscard]] lib::u64 ticks() noexcept;

/**
 * @brief 抢占开关：打开后 `on_tick` 会主动让出。
 * @param[in] on true 打开抢占，false 关闭。
 * @note 默认关：先验协作式切换（`yield`），再验抢占 ——
 *       出问题时才能分清是哪一层错了。
 */
void set_preempt(bool on) noexcept;
[[nodiscard]] bool preempt_enabled() noexcept;

[[nodiscard]] lib::u64 switches() noexcept;    // 累计上下文切换次数（诊断用）
[[nodiscard]] bool all_finished() noexcept;    // 是否所有执行体都已结束
[[nodiscard]] lib::usize entity_count() noexcept;   // 在册执行体数（当前值）

} // namespace kernel::sched

#endif
