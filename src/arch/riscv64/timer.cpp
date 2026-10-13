#include <kernel/arch/csr.hpp>
#include <kernel/arch/timer.hpp>

namespace kernel::arch {

namespace {

constinit lib::u64 g_period = 0;

constexpr lib::u64 Sie_stie     = 1ull << 5;    // S 态定时器中断使能
constexpr lib::u64 Sstatus_sie  = 1ull << 1;    // 全局中断使能

} // namespace

lib::u64 read_time() noexcept
{
    lib::u64 v;
    asm volatile("csrr %0, 0xC01" : "=r"(v));
    return v;
}

void enable_timer_interrupt(lib::u64 period_ticks) noexcept
{
    g_period = period_ticks;
    write_stimecmp(read_time() + period_ticks);
    asm volatile("csrs sie, %0" ::"r"(Sie_stie) : "memory");
    asm volatile("csrs sstatus, %0" ::"r"(Sstatus_sie) : "memory");
}

void disable_timer_interrupt() noexcept
{
    asm volatile("csrc sie, %0" ::"r"(Sie_stie) : "memory");
    asm volatile("csrc sstatus, %0" ::"r"(Sstatus_sie) : "memory");
}

void rearm_timer() noexcept
{
    if (g_period == 0) { return; }
    write_stimecmp(read_time() + g_period);
}

lib::u64 timer_period() noexcept { return g_period; }

void wait_for_interrupt() noexcept { asm volatile("wfi"); }

} // namespace kernel::arch
