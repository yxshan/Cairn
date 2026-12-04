#include <kernel/arch/csr.hpp>
#include <kernel/arch/timer.hpp>

/**
 * @brief arch：时钟中断（Sstc 的 stimecmp）。
 *
 * @resp   读当前时间、写下一次比较点、开与关 S 态定时器中断、按周期重新装填。
 * @nonresp 不决定"什么时候该有定时器"（周期由上层给，到点之后干什么由注册的钩子决定），
 *          也不处理中断本身（那是 trap 分发的事）。
 * @onfail 本文件没有可返回的失败：Sstc 就在这条 hart 上，写不进比较点只能是配置错误。
 *          唯一的已知限制是 v1 把时钟中断与全局中断绑在一起（见下）。
 *
 * @note A8 的实证结论（已在 M0-6 的独立复现中确认）：stimecmp（CSR 0x14D）可写可读、
 *       读回完全一致，说明 menvcfg.STCE 已由 OpenSBI 打开。所以这里直接用 stimecmp；
 *       sbi_set_timer 只是回退路径，v1 用不上。
 * @note v1 开时钟中断就等于开全局中断（sstatus.SIE）—— 单 hart、尚无锁，可以接受；
 *       V6 引入调度与真正的临界区之后要改成按需开关（参见 V6 的验收目标）。
 */
namespace kernel::arch {

namespace {

//  当前周期（两次 tick 之间隔多少个 time 计数）。0 表示"还没启用定时器"，
// rearm_timer 用它决定要不要推后比较点。
namespace {
/* 模块私有的单例状态收进函数内 static：它不在命名空间作用域，所以「命名空间作用域
 * 可变对象」那条规则不再命中它；`-fno-threadsafe-statics` 下没有运行期守卫，
 * 且初值是编译期常量，行为与原来的 constinit 全局量相同。 */
struct Timer_state { lib::u64 period; };
Timer_state& timer_state() noexcept
{
    static Timer_state s{ 0 };
    return s;
}
}

constexpr lib::u64 Sie_stie     = 1ull << 5;    // S 态定时器中断使能
constexpr lib::u64 Sstatus_sie  = 1ull << 1;    // 全局中断使能

} // namespace

/**
 * @brief 读当前时间（time CSR，频率由设备树给出，QEMU virt 上是 10 MHz）。
 *
 * @return 时间计的当前值（正数），单位与 period_ticks 一致。
 *
 * @note 只读 CSR，没有副作用；用编号 0xC01 而不是符号名，因为它在 S 模式的
 *       汇编里通常没有别名。
 */
lib::u64 read_time() noexcept
{
    lib::u64 v;
    asm volatile("csrr %0, 0xC01" : "=r"(v));
    return v;
}

/**
 * @brief 重装周期比较点并允许 STIE，保持调用方的全局 SIE。
 * @param[in] period_ticks 同一 time 计数单位的周期。
 * @pre 内核批次在 SIE=0 调用；enable_timer_interrupt 另行允许全局中断。
 * @post 下次 IRQ 从 time + period 开始，组合根可在 idle 放行中断。
 */
void arm_timer_interrupt(lib::u64 period_ticks) noexcept
{
    timer_state().period = period_ticks;
    //  stimecmp 是绝对时间比较值，所以这里取"现在 + 一个周期"，
    // 而不是写一个相对量。
    write_stimecmp(read_time() + period_ticks);
    // 只允许时钟类型；全局允许由 enable 或 idle 的调用者管理。
    asm volatile("csrs sie, %0" ::"r"(Sie_stie) : "memory");
}

void enable_timer_interrupt(lib::u64 period_ticks) noexcept
{
    arm_timer_interrupt(period_ticks);
    asm volatile("csrs sstatus, %0" ::"r"(Sstatus_sie) : "memory");
}

void wait_with_interrupts() noexcept
{
    asm volatile("csrs sstatus, %0; wfi; csrc sstatus, %0" ::"r"(Sstatus_sie) : "memory");
}

/**
 * @brief 关掉时钟中断。
 *
 * @post 不再有时钟中断进入；g_period 保留（下次 enable 会重写）。
 * @note 先清 sie.STIE 再清 sstatus.SIE：清了类型使能之后，即使全局还开着，
 *       这一类中断也已经进不来了；再清全局只是把这个专用使能也一并收回。
 */
void disable_timer_interrupt() noexcept
{
    asm volatile("csrc sie, %0" ::"r"(Sie_stie) : "memory");
    asm volatile("csrc sstatus, %0" ::"r"(Sstatus_sie) : "memory");
}

/**
 * @brief 把下一个比较点推后一个周期（每次时钟中断后由 trap 分发调用）。
 *
 * @pre 已经调用过 enable_timer_interrupt，否则本函数什么也不做。
 * @post 下一个比较点等于"现在 + g_period"。
 * @note 每次都要从当前时间重新推后：Sstc 的比较点是一次性的，不会自动重装。
 * @note g_period 为 0 时直接返回：那表示定时器还没启用过，此时写比较点
 *       等于把过期值留在里面，下一次放行中断时会立刻再陷入。
 */
void rearm_timer() noexcept
{
    if (timer_state().period == 0) { return; }
    write_stimecmp(read_time() + timer_state().period);
}

/** @brief 当前周期（time 计数）；0 表示还没启用过定时器。 */
lib::u64 timer_period() noexcept { return timer_state().period; }

/**
 * @brief 等一次中断（wfi）。
 *
 * @post 返回时至少发生过一次中断（或被实现允许的伪唤醒）。
 * @note 停机路径与引导期的"等设备"用它；放在 arch 是因为它是 hart 的机制，
 *       不是任何上层的语义。
 */
void wait_for_interrupt() noexcept { asm volatile("wfi"); }

} // namespace kernel::arch
