#ifndef KERNEL_ARCH_TRAP_HPP
#define KERNEL_ARCH_TRAP_HPP

/**
 * @brief arch：trap 入口、trap 帧，以及中断与异常的钩子注册机制。
 *
 * @resp    定义 Trap_frame 的布局与大小、trap 原因的分类、trap 向量的安装、
 *          进入用户态的那条路径，以及可注册的各类钩子（时钟中断、外部中断、
 *          系统调用、用户态故障）与 trap 统计计数。
 * @nonresp 不决定"中断来了该做什么"：`arch` 不认识 `sched` / `dev` / `proc`，
 *          钩子由消费者注册，注册来自组合根或那些模块自己（参见 ADR-0017 §2）。
 * @onfail  没有注册钩子时保持旧行为 `panic`；同一个钩子重复注册会被忽略并返回 false，
 *          这个失败由调用方自己处理。
 *
 * @note Trap_frame 的布局（浮点进入帧，参见 ADR-0020）：
 *       `u64 x[32]`（x[0] 留空以保持"按寄存器号索引"）+ `sepc` + `sstatus` = 272 B，
 *       追加 `f[32]`（f0-f31）+ `fcsr` + 8 B padding = 272 + 256 + 8 + 8 = 544 B。
 * @note 为什么 FP 追加在 `sstatus` 之后而不是插在中间：偏移 `0..271` 的既有约束
 *       （`x[2]@16`、`x[10]@80`、`sepc@256`、`sstatus@264`）一个都不用改，
 *       于是 `boot_seq` / `syscall` 里那些写死的偏移全部保持不变。
 * @note 为什么必须含 `fcsr`：动态舍入模式（`frm`）与 accrued 异常标志都住在它里面，
 *       musl 的 `fesetround()` 会写它 —— 只存 f0-f31（=528）会静默丢掉舍入模式。
 * @note 为什么必须 16 对齐：`trap.S` 把 `frame_va = trap_stack_top - sizeof(Trap_frame)`
 *       直接当 `sp` 用（`trap_stack_top` 页对齐），psABI 要求函数入口 `sp` 16 对齐。
 *       528 与 552 都 ≡ 8 (mod 16)，只有 544 同时满足"含 fcsr"与"16 对齐"。
 * @note `scause` / `stval` 不进帧：它们只读，在分发时从 CSR 现读即可。
 */

#include <kernel/lib/types.hpp>

namespace kernel::arch {

/**
 * @brief 一次陷入时的寄存器现场。
 *
 * @invariant 字段顺序即内存布局，与 `trap.S` 的保存、恢复顺序严格对应；
 *            `boot_seq` 与 `syscall` 里有写死偏移的读用，改顺序会让它们全部失效。
 * @invariant 大小恒为 544 B，且 16 字节对齐（下面两条 static_assert 守着）。
 */
struct Trap_frame {
    lib::u64 x[32]{};    // x[0] 恒 0；x[2] 是陷入前的 sp
    lib::u64 sepc{};
    lib::u64 sstatus{};
    lib::u64 f[32]{};    // f0–f31（参见 ADR-0020）
    lib::u64 fcsr{};     // frm + fflags（`fesetround` 会写）
    lib::u64 pad{};      // 保持 544 = 34×16
};

static_assert(sizeof(Trap_frame) == 544, "Trap_frame 必须是 544 B（ADR-0020）");
static_assert(sizeof(Trap_frame) % 16 == 0, "frame_va = ttop - sizeof 必须仍 16 对齐");

/* 中断原因（`scause` 的高位为 1 时是中断）。 */
enum class Trap_kind : lib::u8 {
    Exception,
    Interrupt,
};

/**
 * @brief 本内核关心的那几个 `scause` 取值。
 *
 * @note 更正（参见 t1 审计 §1.3，源码级 + 本轮 P1 实测）：`MEDELEG` 确实不含 bit 2
 *       （非法指令），但 OpenSBI v1.7 把未委派的非法指令重定向回发起特权级：
 *       `truly_illegal_insn` 走 `sbi_trap_redirect` 写 `scause=2`/`sepc`/`stval`、
 *       `mepc = stvec`、`MPP = S`，然后 `mret`。所以 `scause=2` 看得到，
 *       且 `stval` 就是故障指令的编码（QEMU `cpu_helper.c` 的 `tval = env->bins`）。
 *       因此用户态执行 FP 指令且 `sstatus.FS == Off` 时，本内核会打印
 *       `EXCEPTION scause=0x2 stval=0x<FP 指令编码> sepc=0x<地址> spp=0` 然后 panic。
 *       访问故障（1、5、7）与未对齐（4、6）仍不委派，S 模式看不见。
 */
enum class Trap_cause : lib::u64 {
    Inst_addr_misaligned = 0,
    Illegal_instruction  = 2,      // 经 OpenSBI 重定向回来（见上）
    Breakpoint           = 3,
    Ecall_from_u         = 8,
    Inst_page_fault      = 12,
    Load_page_fault      = 13,
    Store_page_fault     = 15,

    Supervisor_software_irq = (1ull << 63) | 1,
    Supervisor_timer_irq    = (1ull << 63) | 5,
    Supervisor_external_irq = (1ull << 63) | 9,
};

/**
 * @brief 钩子签名：无参数、无返回。注册即生效。
 */
using Hook = void (*)();

void install_trap_vector() noexcept;   // 装真正的向量（引导早期用的是无栈版本）

/**
 * @brief 进入用户态：把位于 `frame_va` 的 `Trap_frame` "恢复"出去。
 *
 * @param[in] frame_va 要恢复的帧的地址。
 * @post `sstatus.SPP = 0`，因此 `sret` 落到 U 模式；同时把 `sscratch` 设成
 *       `frame_va + sizeof(Trap_frame)`。
 * @warning `frame_va` 必须是某个 trap 栈顶部往下 `sizeof(Trap_frame)` 字节处 ——
 *          因为进来之后 `sscratch = frame_va + 544` 会成为用户陷入时的内核栈顶。
 *          把帧放在别处（例如一个孤立的 .bss 全局上）会让用户一陷入就把栈压到
 *          它后面的内存上。
 * @note 定义在 `trap.S`，不返回。
 */
extern "C" [[noreturn]] void arch_enter_user(lib::u64 frame_va) noexcept;

/**
 * @brief U 态 `ecall` 的钩子。
 *
 * @note 签名带帧，因为系统调用要读写寄存器、要推进 `sepc`。
 *       方向参见 ADR-0017 §2：`arch` 定义钩子，`syscall` 注册。
 */
using Ecall_hook = void (*)(Trap_frame&);

/**
 * @brief 注册中断处理。
 * @return 注册成功返回 true；已经有钩子时返回 false 且不改动原钩子。
 * @note 只允许注册一次：钩子是全局单例，后注册者会覆盖先注册者而无人察觉，
 *       所以用返回值把"覆盖"变成显式失败。
 */
[[nodiscard]] bool register_timer_hook(Hook fn) noexcept;
// 完成中断处理后，仅从 U 态进入的陷入才调用；此时该进程的用户帧可写。
[[nodiscard]] bool register_interrupt_resume_hook(Hook fn) noexcept;
[[nodiscard]] bool register_external_hook(Hook fn) noexcept;
[[nodiscard]] bool register_ecall_hook(Ecall_hook fn) noexcept;

/**
 * @brief U 态无法处理的异常（页错误、访问故障、非法指令、断点）的钩子。
 *
 * @note 为什么是钩子而不是直接在这里杀进程（参见 F1，t8 的阻塞点）：
 *       `arch` 不认识 `proc` / `sched`（方向参见 ADR-0017 §2：`arch` 定义钩子、
 *       消费者注册）。"杀哪个进程、投什么信号、什么时候让出"是组合根（`syscall`）的事。
 * @note 不注册时的行为保持旧样（`panic`）—— 引导早期还没有任何进程可言。
 *       注册过之后，U 态的这类异常不再 panic 内核：`sb zero,0(zero)`
 *       （musl 的 `a_crash()`）能 100% 打死整个系统，这在一个多进程内核里
 *       是不可接受的（参见 t8 的实测）。
 */
using Fault_hook = void (*)(Trap_frame&, lib::u64 scause, lib::u64 stval);
[[nodiscard]] bool register_fault_hook(Fault_hook fn) noexcept;

/* 统计（验收与诊断用）。 */
[[nodiscard]] lib::u64 trap_count() noexcept;      // 陷入总次数
[[nodiscard]] lib::u64 timer_irq_count() noexcept; // 时钟中断次数
[[nodiscard]] lib::u64 exception_count() noexcept; // 异常次数
[[nodiscard]] lib::u64 ecall_count() noexcept;     // U 态 ecall 次数

} // namespace kernel::arch

#endif
