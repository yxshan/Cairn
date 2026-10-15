#ifndef KERNEL_TCB_TCB_HPP
#define KERNEL_TCB_TCB_HPP

/* tcb：执行体表示与**上下文切换**（S3.1）。
 *
 * 依赖方向：**`tcb` 不认识 `sched`**（S3.2 刻意收紧的两条规则之一，方向是 `sched → tcb`）。
 *   ⇒ 执行体结束时**不能**自己去 yield；`sched` 在创建时把一个 `Exit_hook` 交给它。
 *
 * 接口用 **`Id`（值）**而不是 `Tcb*` —— F10 禁止裸指针跨越模块接口。*/

#include <kernel/lib/core_optional.hpp>
#include <kernel/lib/types.hpp>

namespace kernel::tcb {

using Id = lib::u32;
inline constexpr Id No_id = 0;

enum class State : lib::u8 { Unused = 0, Ready, Running, Dead };

using Entry     = void (*)();
using Exit_hook = void (*)();

/* 把**当前正在跑的上下文**登记为一个执行体（`sched` 在引导时用它建立 idle）。
 * 返回它的 id。此后 `current()` 有值，切换才有"从哪里保存"可言。 */
[[nodiscard]] Id adopt_current(const char* name) noexcept;

/* 标记为已死（蹦床在入口函数返回后调用）。 */
void mark_dead(Id id) noexcept;

/* 每个执行体一格**用户数据**（`proc` 用它存 pid）。
 * `tcb` **不知道**那是什么 —— 依赖方向仍然是 `proc/sched → tcb`。 */
void set_user_data(Id id, lib::u64 v) noexcept;
[[nodiscard]] lib::u64 user_data(Id id) noexcept;

/* 创建一个执行体：取一个帧当栈，把入口铺在初始栈上，
 * 使**第一次切到它**时 `ret` 进入 `tcb_trampoline`。
 * 由 `sched` 调用（`sched → tcb` ✓）。 */
[[nodiscard]] lib::Optional<Id> create(Entry entry, Exit_hook on_exit, const char* name) noexcept;

/* 回收一个已死的执行体（把栈帧还给 `vm`，并把槽位清干净以便复用）。 */
void destroy(Id id) noexcept;

/* 只把**已经切走**的已死执行体的栈帧还给 `vm`，记录保持 `Dead`。
 * `sched` 在"被换回来"之后调用它 —— 这样死执行体的栈不用等到整批结束才归还，
 * 帧池前沿不会被每一个子进程抬高。 */
void release_stack(Id id) noexcept;

[[nodiscard]] Id    current() noexcept;
[[nodiscard]] State state_of(Id id) noexcept;
[[nodiscard]] const char* name_of(Id id) noexcept;
[[nodiscard]] lib::u64 stack_switches() noexcept;

/* 切换：保存当前上下文、恢复 `next`。**由 `sched` 调用，`tcb` 自己不决定切给谁。** */
void switch_to(Id next) noexcept;

} // namespace kernel::tcb

#endif
