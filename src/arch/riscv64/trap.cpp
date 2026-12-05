#include <kernel/arch/csr.hpp>
#include <kernel/arch/csr.hpp>
#include <kernel/arch/timer.hpp>
#include <kernel/arch/trap.hpp>
#include <kernel/lib/console.hpp>

/**
 * @brief arch：陷入分发与中断钩子。
 *
 * @resp   接收 trap.S 送来的帧，按 scause 分成三类处理：中断（交给注册的中断钩子、
 *         并维护计时器比较点）、U 态 ecall（交给注册的 ecall 钩子）、其它异常
 *         （先把 scause/stval/sepc/spp 打进日志，再决定是交给故障钩子还是 panic）；
 *         同时维护陷入、时钟、异常、系统调用的四个计数。
 * @nonresp 不认识 proc/sched/dev：杀哪个进程、投什么信号、让不让出都是消费者的事
 *         （方向见 ADR-0017 §2 的"arch 定义钩子，消费者注册"，参见
 *         docs/adr/0017-接口形状的七条裁决.md）；也不保存/恢复寄存器（那是 trap.S）。
 * @onfail 认不出的异常最终 panic —— 此时没有恢复的手段可言；
 *         U 态的故障若能交给已注册的故障钩子，则不 panic 内核（见下）。
 *
 * @note 这里没有加锁也没有临界区：单 hart、且进入时硬件已清 sstatus.SIE，
 *       所以分发期间不会被打断（钩子若自己开中断，那是钩子的责任）。
 */
extern "C" void arch_trap_entry();   // 定义在 trap.S

namespace kernel::arch {

namespace {

/* 钩子与计数都是模块内可变状态，各有单一命名的所有者（F4，参见 tools/gates.py）。 */
constinit Fault_hook g_fault_hook  = nullptr;   // U 态异常交给组合根杀进程（F1，参见 tools/gates.py）
constinit Hook     g_timer_hook    = nullptr;
constinit Hook     g_external_hook = nullptr;
constinit Ecall_hook g_ecall_hook  = nullptr;
constinit lib::u64 g_trap_count    = 0;
constinit lib::u64 g_timer_irqs    = 0;
constinit lib::u64 g_exceptions    = 0;
constinit lib::u64 g_ecalls       = 0;

//  诊断：把 scause=2（非法指令）的 stval 解码 —— t1 审计的 (e) 档（参见 docs/v1/子代理-t1-审计.md）。
//
// 为什么需要：MEDELEG 不含 bit 2，非法指令不委派到 S 模式；但 OpenSBI v1.7
// 会把它重定向回发起特权级（sbi_illegal_insn.c 的 sbi_trap_redirect：
// 写 scause/sepc/stval，mepc = stvec，MPP = S）。于是这条异常会出现在
// 我们自己的日志里，而 stval 就是故障指令的 32 位编码（QEMU 实测）。
//
// 而"用户态执行 FP 指令 + sstatus.FS == Off"恰好是这条路径最常见的来源
// （busybox 是硬浮点二进制）。所以这里不打印一个光秃秃的十六进制数，而是直接说
// "这是哪一类 FP 指令" —— 让日志自己回答"是不是 FP 没开"。
//
// 只解码"从没把 FS 打开"这一类故障（fld/fsd/fadd.d…），因此是纯诊断：
// 不认识的一律回"非 FP"，不会把别的故障误报成 FP。
[[nodiscard]] const char* decode_illegal(const lib::u64 stval) noexcept
{
    //  指令是 32 位的；但 stval 偶尔带上 0xFFFFFFFF 前缀（未对齐读）。
    // 必须先看 2 位的 quadrant：RVC 的压缩 FP 指令（c.fld/c.fsd/c.fldsp/
    // c.fsdsp）只有 16 位，按 32 位分解会得到 0x3782 & 0x7F = 2 这类无意义的
    // "major opcode"（P1 实测就是这条：stval=0x3782 其实是 c.fld fa5,32(sp)）。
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
        //  先推后比较点、再干活：钩子里的工作可能耗时，若先干活再推，
        // 比较点早就过期，返回时会立刻再陷入一次（中断风暴）。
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

Hook& interrupt_resume_hook() noexcept
{
    static Hook hook = nullptr;
    return hook;
}

void dispatch_interrupt(lib::u64 scause, const Trap_frame& frame) noexcept
{
    handle_interrupt(scause & ~(1ull << 63));
    const auto resume = interrupt_resume_hook();
    if (((frame.sstatus >> 8) & 1) == 0 && resume != nullptr) { resume(); }
}

} // namespace

/**
 * @brief 安装真正的陷入向量（引导早期用的是 boot.S 里那个无栈版本）。
 *
 * @post stvec 指向 arch_trap_entry；此后每次陷入都从这里进。
 * @note 函数地址转整数是 arch 的豁免点（ADR-0015 §1.5，参见
 *       docs/adr/0015-模块表与门禁的补全.md）。
 */
void install_trap_vector() noexcept
{
    //  函数地址转整数：这是 arch，ADR-0015 §1.5 的豁免点，参见
    // docs/adr/0015-模块表与门禁的补全.md。
    asm volatile("csrw stvec, %0" ::"r"(reinterpret_cast<lib::u64>(&::arch_trap_entry)) : "memory");
}

/** @brief 注册时钟中断钩子。只允许注册一次；重复注册（或传空）返回 false。 */
bool register_timer_hook(Hook fn) noexcept { return register_once(g_timer_hook, fn); }

bool register_interrupt_resume_hook(Hook fn) noexcept { return register_once(interrupt_resume_hook(), fn); }

/** @brief 注册外部中断（PLIC）钩子。只允许注册一次；重复注册（或传空）返回 false。 */
bool register_external_hook(Hook fn) noexcept { return register_once(g_external_hook, fn); }

/**
 * @brief 注册系统调用钩子（U 态 ecall）。
 *
 * @param[in] fn 处理函数，签名带帧（系统调用要读写寄存器、要推进 sepc）。
 * @return 成功 true；fn 为空或已经注册过则 false。
 */
bool register_ecall_hook(Ecall_hook fn) noexcept
{
    if (fn == nullptr || g_ecall_hook != nullptr) { return false; }
    g_ecall_hook = fn;
    return true;
}

/**
 * @brief 注册 U 态故障钩子（页错误等）——与 ecall 同一个模式。
 *
 * @param[in] fn 处理函数，签名带帧与 scause/stval。
 * @return 成功 true；fn 为空或已经注册过则 false。
 */
bool register_fault_hook(Fault_hook fn) noexcept
{
    if (fn == nullptr || g_fault_hook != nullptr) { return false; }
    g_fault_hook = fn;
    return true;
}

//  哪些 U 态异常应当"杀掉这个进程"而不是打死内核（F1，参见 tools/gates.py）。
//
// 为什么把 2（非法指令）/0（取指未对齐）/3（断点）也算进来：
// 2 = 用户执行了非法指令（FP 未开、或真的非法），对应 SIGILL，Linux 也是杀进程；
// 3 = 用户执行 ebreak（RISC-V 的调试陷阱），对应 SIGTRAP；
// 0 = 取指未对齐，对应 SIGBUS。
// 12/13/15 = 取指/载入/存储页错误，对应 SIGSEGV（F1 的原始场景，参见 tools/gates.py）。
// 1/5/7 = 取指/载入/存储访问故障（权限位不允许）。MEDELEG 没有委派它们
// （t1 审计 §1.2 复核过，参见 docs/v1/子代理-t1-审计.md），所以今天在 S 模式里
// 看不到；但如果哪天委派了、或者 OpenSBI 像 scause=2 那样把它重定向回来，
// 走的是同一条"杀进程"路径。
// 4/6 = 未对齐的载入/存储，同理。
[[nodiscard]] constexpr bool user_fault_kills_process(lib::u64 scause) noexcept
{
    switch (scause) {
    case 0: case 1: case 2: case 3: case 4: case 5: case 6: case 7:
    case 12: case 13: case 14: case 15:
        return true;
    default:
        return false;
    }
}
static_assert(user_fault_kills_process(13) && user_fault_kills_process(15));
static_assert(user_fault_kills_process(2) && user_fault_kills_process(5));
static_assert(!user_fault_kills_process(8));    // ecall 不是"故障"（单独一条路径）
static_assert(!user_fault_kills_process(63));

/** @brief 累计陷入次数（验收与诊断用）。 */
lib::u64 trap_count() noexcept { return g_trap_count; }
/** @brief 累计时钟中断次数。 */
lib::u64 timer_irq_count() noexcept { return g_timer_irqs; }
/** @brief 累计异常次数（不含 ecall 与中断）。 */
lib::u64 exception_count() noexcept { return g_exceptions; }
/** @brief 累计系统调用（U 态 ecall）次数。 */
lib::u64 ecall_count() noexcept { return g_ecalls; }

/**
 * @brief 陷入分发的总入口：由 trap.S 在保存完帧之后调用。
 *
 * @param[in,out] frame 陷入帧；ecall 路径与故障路径都可能改写它（进程状态在这里被改）。
 *
 * @pre frame 是 trap.S 按 trap.hpp 的布局摆好的帧（x[0..31]、sepc、sstatus、f[]、fcsr）。
 * @post 正常路径下返回，由 trap.S 恢复现场并 sret；故障路径若交给钩子则不返回。
 * @irq 只在陷入上下文里被调用（进入时硬件已清 sstatus.SIE），不会被同 hart 的
 *      另一个陷入重入。
 * @warning 认不出的异常在写完日志之后 panic；这是刻意的 —— 内核自己出错时
 *          继续跑只会让现象更难追。
 * @note 定义在命名空间内（否则够不到本文件内部的状态），但用 C 链接名，
 *       以免汇编侧的名字修饰问题。
 */
extern "C" void arch_dispatch_trap(Trap_frame* frame) noexcept
{
    using lib::u64;

    ++g_trap_count;

    const u64 scause = read_scause();
    const u64 stval  = read_stval();


    if ((scause >> 63) != 0) {          // 中断
        dispatch_interrupt(scause, *frame);
    } else if (scause == 8) {
        /* U 态 ecall = 系统调用 */
        ++g_ecalls;
        if (g_ecall_hook != nullptr) { g_ecall_hook(*frame); }
        //  没有处理者的 ecall 是配置错误（装配时忘了注册），
        // 继续返回会让用户态在"什么都没发生"的状态下往下跑。
        else { lib::panic("ecall from U-mode but no handler registered"); }
    } else {
        ++g_exceptions;
        /* SPP == 0 表示这次陷入来自 U 模式；先记下来，后面决定是杀进程还是 panic。 */
        const bool from_u = ((frame->sstatus >> 8) & 1) == 0;      // SPP == 0 即来自 U 模式
        lib::kprintf("EXCEPTION scause=0x%x stval=0x%x sepc=0x%x spp=%u\n", scause, stval,
                     frame->sepc, static_cast<unsigned long>((frame->sstatus >> 8) & 1));

        //  来自 U 模式的故障不能 panic 内核（F1，t8 的 blocker；参见 docs/v1/子代理-t8-独立验证.md）。
        // 旧实现在这里无条件 panic，于是用户态一条 sb zero,0(zero)（musl 的
        // a_crash()）就能停掉整个系统（那一轮 100% 复现）。正常语义是"杀掉这个进程"
        // （SIGSEGV/SIGILL…），内核继续服务其他进程。内核自己的故障（SPP==1）
        // 仍然 panic —— 那才是真 bug。
        if (from_u && user_fault_kills_process(scause) && g_fault_hook != nullptr) {
            lib::kprintf("  ↑ 来自 U 模式的故障 ⇒ 交给组合根**杀掉该进程**（不 panic 内核）\n");
            g_fault_hook(*frame, scause, stval);
            /* 钩子不返回（sched::exit_current 不返回）。走到了说明钩子违约了。 */
            lib::panic("fault hook returned (它必须杀掉进程并不返回)");
        }
        //  诊断档（t1 审计的 (e) 档，参见 docs/v1/子代理-t1-审计.md）：
        // scause=2 是经 OpenSBI 重定向回来的非法指令，这里说清它是什么。
        // stval 是故障指令的编码，用 riscv64-elf-objdump -d 在该 sepc 附近
        // 可以直接对上那一条指令。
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

    //  走到这里的只有两类：MEDELEG 委派过来的异常（页错误等），以及注册过的
    // ecall 钩子返回。OpenSBI 重定向回来的非法指令（scause=2）见 trap.hpp 的
    // Trap_cause（访问故障 1,5,7 与未对齐 4,6 仍不委派，S 模式看不见）。
}

} // namespace kernel::arch
