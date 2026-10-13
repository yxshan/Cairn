#ifndef KERNEL_ARCH_TIMER_HPP
#define KERNEL_ARCH_TIMER_HPP

/* arch：时钟中断（Sstc 的 `stimecmp`）。
 *
 * **A8 的实证结论**（已在 M0-6 的独立复现中确认）：
 *   `stimecmp`（CSR `0x14D`）可写可读、读回完全一致 ⇒ `menvcfg.STCE` 已由 OpenSBI 打开。
 *   所以这里**直接用 `stimecmp`**；`sbi_set_timer` 只是回退路径，v1 用不上。*/

#include <kernel/lib/types.hpp>

namespace kernel::arch {

/* 当前时间（`time` CSR，频率由设备树给出 = 10 MHz）。 */
[[nodiscard]] lib::u64 read_time() noexcept;

/* 打开时钟中断：`stimecmp = time + period`，并放行 `sie.STIE` 与 `sstatus.SIE`。
 *
 * ⚠️ v1 是**全局开中断**（`sstatus.SIE`）——单 hart、尚无锁，可以接受；
 *    V6 引入调度与真正的临界区后要改成按需开关。 */
void enable_timer_interrupt(lib::u64 period_ticks) noexcept;

void disable_timer_interrupt() noexcept;

/* 由 trap 分发在每次时钟中断后调用：把下一个比较点推后一个周期。 */
void rearm_timer() noexcept;

[[nodiscard]] lib::u64 timer_period() noexcept;

/* 等一次中断（`wfi`）。放在这里是因为它是 `arch` 的机制。 */
void wait_for_interrupt() noexcept;

} // namespace kernel::arch

#endif
