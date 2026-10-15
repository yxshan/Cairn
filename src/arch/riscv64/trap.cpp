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

/* ★ 诊断（t1 审计 (e) 档）：把 `scause=2`（非法指令）的 `stval` **解码**。
 *
 * 为什么需要：`MEDELEG` 不含 bit 2，非法指令**不委派**到 S 模式；但 OpenSBI v1.7
 * 会把它**重定向回发起特权级**（`sbi_illegal_insn.c` → `sbi_trap_redirect`：
 * 写 `scause`/`sepc`/`stval`，`mepc = stvec`，`MPP = S`）。于是这条异常会出现在
 * **我们自己的日志**里，而 `stval` 就是**故障指令的 32 位编码**（QEMU 实测）。
 *
 * 而"用户态执行 FP 指令 + `sstatus.FS == Off`"恰好是这条路径最常见的来源
 * （busybox 是硬浮点二进制）。所以这里不打印一个光秃秃的十六进制数，而是直接说
 * "这是哪一类 FP 指令" —— 让日志自己回答"是不是 FP 没开"。
 *
 * 只解码**从没把 FS 打开**这一类故障（`fld`/`fsd`/`fadd.d`…），因此是纯诊断。 */
[[nodiscard]] const char* decode_illegal(const lib::u64 stval) noexcept
{
    /* 指令是 32 位的；但 `stval` 偶尔带上 0xFFFFFFFF 前缀（未对齐读）。
     * ★ **必须先看 2 位的 quadrant**：RVC 的压缩 FP 指令（`c.fld`/`c.fsd`/`c.fldsp`/
     *   `c.fsdsp`）只有 16 位，按 32 位分解会得到 `0x3782 & 0x7F = 2` 这类无意义的
     *   "major opcode"（P1 实测就是这条：`stval=0x3782` 其实是 `c.fld fa5,32(sp)`）。 */
    const auto insn = static_cast<lib::u32>(stval & 0xFFFF'FFFFull);
    const lib::u32 quad = insn & 0x3u;
    if (quad != 0x3u) {                                  // 压缩指令（RVC）
        const lib::u32 funct3 = (insn >> 13) & 0x7u;
        if (quad == 0x0u && (funct3 == 0x1u || funct3 == 0x3u)) {
            return "C.FLD / C.FLDSP（压缩的 FP 载入）";
        }
        if (quad == 0x2u && (funct3 == 0x1u || funct3 == 0x3u)) {
            return "C.FSD / C.FSDSP（压缩的 FP 存储）";
        }
        return "压缩指令，非 FP";
    }
    switch (insn & 0x7Fu) {
    case 0x07u:  return "LOAD-FP (fld/flw)";        // 需要 sstatus.FS != Off
    case 0x27u:  return "STORE-FP (fsd/fsw)";       // 需要 sstatus.FS != Off
    case 0x43u:  return "FMADD";
    case 0x47u:  return "FMSUB";
    case 0x4Bu:  return "FNMSUB";
    case 0x4Fu:  return "FNMADD";
    case 0x53u:  return "OP-FP (fadd/fmul/fcvt/fmv/fcsr…)";
    case 0x73u:  return "SYSTEM (csrrw/csrr…) —— 未实现的 CSR 访问";
    default:     return "非 FP（见 stval 编码，用 objdump 对照）";
    }
}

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
        /* ★ 诊断档（t1 审计 (e)）：`scause=2` 经 OpenSBI 重定向回来 —— 说清它是什么。
         *   `stval` 是故障指令的编码，用 `riscv64-elf-objdump -d` 在该 `sepc` 附近
         *   可以直接对上那一条指令。 */
        if (scause == static_cast<u64>(Trap_cause::Illegal_instruction)) {
            lib::kprintf("  ↑ scause=2 = 非法指令（经 OpenSBI 重定向回 S 模式）。"
                         "stval=0x%x 是**故障指令编码**，属于 %s。\n",
                         stval, decode_illegal(stval));
            lib::kprintf("   若这是 FP 指令：`sstatus.FS` 当前 = %u（0=Off）。"
                         "U 态要能用 F/D 必须 FS != Off（见 ADR-0020）。\n",
                         static_cast<unsigned long>((frame->sstatus >> 13) & 3));
        }
        lib::panic("unhandled exception in S-mode");
    }

    /* 异常。能走到这里的只有 MEDELEG 委派过来的那些（页错误等），
     * **以及 OpenSBI 重定向回来的非法指令（`scause=2`）** —— 见 `trap.hpp` 的 `Trap_cause`。
     * 访问故障(1,5,7)/未对齐(4,6) 仍不委派，S 模式看不见。 */
}

} // namespace kernel::arch
