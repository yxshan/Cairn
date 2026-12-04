#ifndef KERNEL_TCB_TCB_HPP
#define KERNEL_TCB_TCB_HPP

/**
 * @brief tcb：执行体的表示、创建、销毁与上下文切换。
 *
 * @resp    登记执行体、为执行体准备初始栈、标记已死与回收、切换上下文，
 *          以及每个执行体一格用户数据。
 * @nonresp 不认识 `sched`：本模块不决定"接下来跑谁"，切换由 `sched` 调用；
 *          执行体结束时也不自己去让出。依赖方向是 `sched` 指向 `tcb`
 *          （刻意收紧的规则之一，参见 S3.2）。
 * @onfail  创建失败（没有可用槽位或拿不到栈帧）返回空 Optional；对无效 id 的操作
 *          静默无效或返回空，不 panic。
 *
 * @note 接口用 `Id`（值）而不是 `Tcb*`：裸指针不得跨越模块接口（参见 F10）。
 * @note 执行体结束时为什么不能自己 yield：正是"`tcb` 不认识 `sched`"这条依赖规则
 *       的结果 —— `sched` 在创建时把一个 `Exit_hook` 交给它。
 */

#include <kernel/lib/core_optional.hpp>
#include <kernel/lib/types.hpp>

namespace kernel::tcb {

using Id = lib::u32;
inline constexpr Id No_id = 0;

enum class State : lib::u8 { Unused = 0, Ready, Running, Blocked, Dead };

using Entry     = void (*)();
using Exit_hook = void (*)();

/** @brief 把当前正在跑的上下文登记为一个执行体（`sched` 在引导时用它建立 idle）。
 * 返回它的 id。此后 `current()` 有值，切换才有"从哪里保存"可言。 */
[[nodiscard]] Id adopt_current(const char* name) noexcept;

/** @brief 标记为已死（蹦床在入口函数返回后调用）。 */
void mark_dead(Id id) noexcept;

/** @brief 仅当前 Running 可睡眠；仅 Blocked 可唤醒，不复活 Dead。 */
[[nodiscard]] bool block_current() noexcept;
void make_ready(Id id) noexcept;

/** @brief 每个执行体一格用户数据（`proc` 用它存 pid）。
 * `tcb` 不知道那是什么 —— 依赖方向仍然是 `proc`/`sched` 指向 `tcb`。 */
void set_user_data(Id id, lib::u64 v) noexcept;
[[nodiscard]] lib::u64 user_data(Id id) noexcept;

/** @brief 创建一个执行体：取一个帧当栈，把入口铺在初始栈上，
 * 使第一次切到它时 `ret` 进入 `tcb_trampoline`。
 * 由 `sched` 调用（方向 `sched` 指向 `tcb`，合法）。 */
[[nodiscard]] lib::Optional<Id> create(Entry entry, Exit_hook on_exit, const char* name) noexcept;

/** @brief 回收一个已死的执行体（把栈帧还给 `vm`，并把槽位清干净以便复用）。 */
void destroy(Id id) noexcept;

/** @brief 只把已经切走的已死执行体的栈帧还给 `vm`，记录保持 `Dead`。
 * `sched` 在"被换回来"之后调用它 —— 这样死执行体的栈不用等到整批结束才归还，
 * 帧池前沿不会被每一个子进程抬高。 */
void release_stack(Id id) noexcept;

/**
 * @brief 当前正在执行的执行体。
 * @return 它的 id；引导早期还没有登记任何执行体时返回 `No_id`。
 */
[[nodiscard]] Id    current() noexcept;
[[nodiscard]] State state_of(Id id) noexcept;   // 无效 id 一律报 Unused
[[nodiscard]] const char* name_of(Id id) noexcept;   // 无效 id 返回空名字而非空指针
[[nodiscard]] lib::u64 stack_switches() noexcept;    // 累计切换次数（诊断与验收用）

/** @brief 切换：保存当前上下文、恢复 `next`。由 `sched` 调用，`tcb` 自己不决定切给谁。 */
void switch_to(Id next) noexcept;

} // namespace kernel::tcb

#endif
