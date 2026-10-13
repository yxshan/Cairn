#include <kernel/arch/csr.hpp>
#include <kernel/arch/csr.hpp>
#include <kernel/arch/timer.hpp>
#include <kernel/arch/trap.hpp>
#include <kernel/lib/console.hpp>

/* arch：trap 分发与中断钩子（ADR-0017 §2：**arch 定义钩子，消费者注册**）。*/

extern "C" void arch_trap_entry();   // 定义在 trap.S

namespace kernel::arch {

namespace {

/* F4 的单一命名的所有者 */
constinit Hook     g_timer_hook    = nullptr;
constinit Hook     g_external_hook = nullptr;
constinit Ecall_hook g_ecall_hook  = nullptr;
constinit lib::u64 g_trap_count    = 0;
constinit lib::u64 g_timer_irqs    = 0;
constinit lib::u64 g_exceptions    = 0;
constinit lib::u64 g_ecalls       = 0;

[[nodiscard]] bool register_once(Hook& slot, Hook fn) noexcept
{
    if (fn == nullptr || slot != nullptr) { return false; }   // 不允许重复注册
    slot = fn;
    return true;
}

void handle_interrupt(lib::u64 code) noexcept
{
    switch (code) {
    case 5:                                        // S 态定时器
        ++g_timer_irqs;
        rearm_timer();                             // 先推后比较点，再干活
        if (g_timer_hook != nullptr) { g_timer_hook(); }
        break;
    case 9:                                        // S 态外部（PLIC）
        if (g_external_hook != nullptr) { g_external_hook(); }
        break;
    case 1:                                        // S 态软件中断：v1 不用
        break;
    default:
        break;
    }
}

} // namespace

void install_trap_vector() noexcept
{
    /* 函数地址 → 整数：这是 `arch`，ADR-0015 §1.5 的豁免点。 */
    asm volatile("csrw stvec, %0" ::"r"(reinterpret_cast<lib::u64>(&::arch_trap_entry)) : "memory");
}

bool register_timer_hook(Hook fn) noexcept { return register_once(g_timer_hook, fn); }
bool register_external_hook(Hook fn) noexcept { return register_once(g_external_hook, fn); }

bool register_ecall_hook(Ecall_hook fn) noexcept
{
    if (fn == nullptr || g_ecall_hook != nullptr) { return false; }
    g_ecall_hook = fn;
    return true;
}

lib::u64 trap_count() noexcept { return g_trap_count; }
lib::u64 timer_irq_count() noexcept { return g_timer_irqs; }
lib::u64 exception_count() noexcept { return g_exceptions; }
lib::u64 ecall_count() noexcept { return g_ecalls; }

/* 由 `trap.S` 调用。**定义在命名空间内**（否则够不到本文件内部的状态），
 * 但用 C 链接名以免汇编侧的名字修饰问题。 */
extern "C" void arch_dispatch_trap(Trap_frame* frame) noexcept
{
    using lib::u64;

    ++g_trap_count;

    const u64 scause = read_scause();
    const u64 stval  = read_stval();


    if ((scause >> 63) != 0) {          // 中断
        handle_interrupt(scause & ~(1ull << 63));
    } else if (scause == 8) {
        /* U 态 ecall = 系统调用 */
        ++g_ecalls;
        if (g_ecall_hook != nullptr) { g_ecall_hook(*frame); }
        else { lib::panic("ecall from U-mode but no handler registered"); }
    } else {
        ++g_exceptions;
        lib::kprintf("EXCEPTION scause=0x%x stval=0x%x sepc=0x%x spp=%u\n", scause, stval,
                     frame->sepc, static_cast<unsigned long>((frame->sstatus >> 8) & 1));
        lib::panic("unhandled exception in S-mode");
    }

    /* 异常。能走到这里的只有 MEDELEG 委派过来的那些 —— 非法指令/访问故障/未对齐
     * **不委派**，它们会落到 M 模式、S 模式看不见（P4 实测）。 */
}

} // namespace kernel::arch
