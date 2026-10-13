#ifndef KERNEL_ARCH_TRAP_HPP
#define KERNEL_ARCH_TRAP_HPP

/* arch：trap 入口、trap 帧、以及**中断钩子的注册机制**。
 *
 * `Trap_frame` 的布局（裁掉 X4 的 272 vs 288 之争）：
 *   `u64 x[32]`（x[0] 留空以保持"按寄存器号索引"）+ `sepc` + `sstatus` = **272 B**。
 *   **不保存浮点**：v1 全程不使用 FP（`-mabi=lp64` 且内核里没有浮点运算），
 *   且用户态尚不存在（V8 才有）。**A1（busybox 是否用浮点）要到 V8 才有意义**——
 *   届时若需要，帧会长到 272 + 264 = 536 B。
 *
 *   `scause` / `stval` **不进帧**：它们只读，在分发时从 CSR 现读即可。
 *
 * 中断钩子的方向（ADR-0017 §2）：**`arch` 定义钩子，消费者注册**。
 *   `arch` 不认识 `sched`/`dev`；注册来自组合根或那些模块自己。*/

#include <kernel/lib/types.hpp>

namespace kernel::arch {

struct Trap_frame {
    lib::u64 x[32]{};    // x[0] 恒 0；x[2] 是陷入前的 sp
    lib::u64 sepc{};
    lib::u64 sstatus{};
};

static_assert(sizeof(Trap_frame) == 272, "Trap_frame 必须是 272 B（X4 的裁决）");

/* 中断原因（`scause` 的高位为 1 时是中断）。 */
enum class Trap_kind : lib::u8 {
    Exception,
    Interrupt,
};

/* 我们关心的那几个 `scause`。
 * ⚠️ MEDELEG 实测：**非法指令(2) / 访问故障(1,5,7) / 未对齐(4,6) 都不委派到 S 模式**
 *    —— 它们会落到 M 模式，S 模式看不见。能到这里的异常只有
 *    0（取指未对齐）、3（断点）、8（U 态 ecall）、12/13/15（页错误）与少数几个。 */
enum class Trap_cause : lib::u64 {
    Inst_addr_misaligned = 0,
    Breakpoint           = 3,
    Ecall_from_u         = 8,
    Inst_page_fault      = 12,
    Load_page_fault      = 13,
    Store_page_fault     = 15,

    Supervisor_software_irq = (1ull << 63) | 1,
    Supervisor_timer_irq    = (1ull << 63) | 5,
    Supervisor_external_irq = (1ull << 63) | 9,
};

/* 钩子签名：无参数、无返回。注册即生效。 */
using Hook = void (*)();

void install_trap_vector() noexcept;   // 装真正的向量（引导早期用的是无栈版本）

/* 进入用户态：把位于 `frame_va` 的 `Trap_frame` "恢复"出去。
 * `sstatus.SPP = 0` ⇒ `sret` 落到 **U 模式**；同时把 `sscratch` 设成 `frame_va + 272`。
 *
 * ⚠️ **`frame_va` 必须是某个 trap 栈顶部往下 272 字节处** —— 因为进来之后
 *    `sscratch = frame_va + 272` 会成为**用户陷入时的内核栈顶**。
 *    把帧放在别处（例如一个孤立的 .bss 全局上）会让用户一陷入就把栈压到它后面的内存上。
 *    定义在 `trap.S`，**不返回**。 */
extern "C" [[noreturn]] void arch_enter_user(lib::u64 frame_va) noexcept;

/* U 态 `ecall` 的钩子。**签名带帧** —— 系统调用要读写寄存器、要推进 `sepc`。
 * 方向照 ADR-0017 §2：`arch` 定义钩子，`syscall` 注册。 */
using Ecall_hook = void (*)(Trap_frame&);



/* 注册中断处理。**只允许注册一次**（重复注册会被忽略并返回 false）。 */
[[nodiscard]] bool register_timer_hook(Hook fn) noexcept;
[[nodiscard]] bool register_external_hook(Hook fn) noexcept;
[[nodiscard]] bool register_ecall_hook(Ecall_hook fn) noexcept;

/* 统计（验收与诊断用）。 */
[[nodiscard]] lib::u64 trap_count() noexcept;
[[nodiscard]] lib::u64 timer_irq_count() noexcept;
[[nodiscard]] lib::u64 exception_count() noexcept;
[[nodiscard]] lib::u64 ecall_count() noexcept;

} // namespace kernel::arch

#endif
