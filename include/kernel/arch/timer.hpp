#ifndef KERNEL_ARCH_TIMER_HPP
#define KERNEL_ARCH_TIMER_HPP

/**
 * @brief arch：时钟中断的机制（Sstc 的 `stimecmp`）。
 *
 * @resp    读时间、设定下一个比较点、开关时钟中断、重新武装，以及等待中断（`wfi`）。
 * @nonresp 不决定"中断到点后该做什么"：调度与时间片的语义属于 `sched`，
 *          本模块只负责按时把中断送达。
 * @onfail  时间源与比较寄存器都是硬件寄存器，没有失败返回；读不到就是平台不支持
 *          （Sstc 不可用时才考虑 SBI 定时器回退路径，见下面的实证结论）。
 *
 * @note A8 的实证结论（已在 M0-6 的独立复现中确认）：
 *       `stimecmp`（CSR `0x14D`）可写可读、读回完全一致，说明 `menvcfg.STCE`
 *       已由 OpenSBI 打开。所以这里直接用 `stimecmp`；`sbi_set_timer` 只是回退路径，
 *       v1 用不上。
 * @irq  本文件的函数都在关中断或短临界区语境下被调用（`enable_timer_interrupt`
 *       本身就是开中断的操作），自身不睡眠。
 */

#include <kernel/lib/types.hpp>

namespace kernel::arch {

/**
 * @brief 读当前时间。
 * @return `time` CSR 的原始计数。
 * @note 频率由设备树给出（本平台 10 MHz），所以"多少 tick 等于多少毫秒"要按它换算。
 */
[[nodiscard]] lib::u64 read_time() noexcept;

/**
 * @brief 打开时钟中断：`stimecmp = time + period`，并放行 `sie.STIE` 与 `sstatus.SIE`。
 *
 * @param[in] period_ticks 第一个周期的长度（`time` 的 tick 数）。
 * @post 此后每过一个周期触发一次时钟中断。
 * @note v1 是全局开中断（`sstatus.SIE`）——单 hart、尚无锁，可以接受；
 *       引入调度与真正的临界区之后要改成按需开关（参见 V6）。
 * @warning 全开中断期间任何代码都不再受保护：调用点之后立刻进入的临界区
 *          必须自己重新关中断。
 */
void enable_timer_interrupt(lib::u64 period_ticks) noexcept;

/** @brief 仅重装定时器并允许 STIE，保持全局 SIE；内核批次在 SIE=0 时调用。 */
void arm_timer_interrupt(lib::u64 period_ticks) noexcept;

/** @brief idle 专用：前置 SIE=0；临时放行中断并 WFI，返回时再次关闭 SIE。 */
void wait_with_interrupts() noexcept;

/**
 * @brief 关掉时钟中断（清 `sie.STIE` 与 `sstatus.SIE`）。
 * @post 不再产生时钟中断；已经置位的待处理中断不受影响。
 */
void disable_timer_interrupt() noexcept;

/**
 * @brief 把下一个比较点推后一个周期。
 * @note 由 trap 分发在每次时钟中断后调用：如果不重新武装，`stimecmp` 会一直小于当前
 *       时间，中断就变成"每时每刻都在触发"，把 CPU 时间全吃掉。
 */
void rearm_timer() noexcept;

/**
 * @brief 当前的周期长度（tick 数）。
 * @return `enable_timer_interrupt` 设定的那个周期。
 */
[[nodiscard]] lib::u64 timer_period() noexcept;

/**
 * @brief 等待一次中断（`wfi`）。
 * @note 放在 arch 是因为它是一条特权指令式的硬件机制，别的模块不该自己写内联汇编。
 * @warning `wfi` 在中断被全局屏蔽时可能立即返回（实现相关），
 *          因此不能把"睡够时间"寄托在它身上。
 */
void wait_for_interrupt() noexcept;

} // namespace kernel::arch

#endif
