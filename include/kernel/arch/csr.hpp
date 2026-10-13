#ifndef KERNEL_ARCH_CSR_HPP
#define KERNEL_ARCH_CSR_HPP

/* arch：CSR 与页表硬件操作（S3.1 的 arch 职责）。
 * `vm` 决定**何时**刷新；`arch` **执行**刷新（ADR-0015 §1.6）。*/

#include <kernel/lib/types.hpp>

namespace kernel::arch {

[[nodiscard]] inline lib::u64 read_satp() noexcept
{
    lib::u64 v; asm volatile("csrr %0, satp" : "=r"(v)); return v;
}

inline void write_satp(lib::u64 v) noexcept { asm volatile("csrw satp, %0" ::"r"(v) : "memory"); }

[[nodiscard]] inline lib::u64 read_sstatus() noexcept
{
    lib::u64 v; asm volatile("csrr %0, sstatus" : "=r"(v)); return v;
}

[[nodiscard]] inline lib::u64 read_scause() noexcept
{
    lib::u64 v; asm volatile("csrr %0, scause" : "=r"(v)); return v;
}

[[nodiscard]] inline lib::u64 read_sscratch() noexcept
{
    lib::u64 v; asm volatile("csrr %0, sscratch" : "=r"(v)); return v;
}

[[nodiscard]] inline lib::u64 read_stval() noexcept
{
    lib::u64 v; asm volatile("csrr %0, stval" : "=r"(v)); return v;
}

[[nodiscard]] inline lib::u64 read_stvec() noexcept
{
    lib::u64 v; asm volatile("csrr %0, stvec" : "=r"(v)); return v;
}

/* 当前 PC。用于验证 higher-half 真的生效。 */
[[nodiscard]] inline lib::u64 current_pc() noexcept
{
    lib::u64 pc; asm volatile("auipc %0, 0" : "=r"(pc)); return pc;
}

/* 全量刷新 TLB。允许过度刷新（规范明确允许），故这是合法且正确的降级实现。 */
inline void sfence_vma_all() noexcept { asm volatile("sfence.vma" ::: "memory"); }

/* 按地址刷新（rs1 != x0 只作用于叶 PTE）。 */
inline void sfence_vma_addr(lib::u64 va) noexcept
{
    asm volatile("sfence.vma %0, x0" ::"r"(va) : "memory");
}

/* `stimecmp`（Sstc 扩展的定时器比较寄存器）。
 * 用数值而不是助记符 —— 本机 GNU as 未必认得 `stimecmp` 这个名字。 */
inline constexpr lib::u64 Csr_stimecmp = 0x14D;

[[nodiscard]] inline lib::u64 read_stimecmp() noexcept
{
    lib::u64 v; asm volatile("csrr %0, 0x14D" : "=r"(v)); return v;
}

inline void write_stimecmp(lib::u64 v) noexcept
{
    asm volatile("csrw 0x14D, %0" ::"r"(v) : "memory");
}

/* Sv39 的 satp 值：mode=8，ASID=0。 */
[[nodiscard]] constexpr lib::u64 make_satp(lib::u64 root_pa) noexcept
{
    return (8ull << 60) | ((root_pa >> 12) & 0x0FFF'FFFF'FFFFull);
}

inline constexpr lib::u64 Sv39_mode = 8;

} // namespace kernel::arch

#endif
