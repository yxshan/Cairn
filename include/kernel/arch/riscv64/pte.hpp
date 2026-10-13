#ifndef KERNEL_ARCH_RISCV64_PTE_HPP
#define KERNEL_ARCH_RISCV64_PTE_HPP

/* arch：Sv39 的 PTE 位域与构造（S3.1 的 arch 职责："页表硬件操作"）。
 *
 * `vm` 决定映射什么；`arch` 知道 PTE 长什么样。
 *
 * ⚠️ 引导期页表由 `boot.S` 用**硬编码的立即数**建立（汇编读不到本头文件）。
 *    两者的同步不是靠人记，而是靠 **引导后的交叉核对**：
 *    `boot_seq.cpp` 会把汇编建出来的 PTE 与本文件算出来的值**逐一比对**。
 *    定义一改，那次核对就会失败——这是本文件唯一防漂移的机制，别删。*/

#include <kernel/lib/types.hpp>

namespace kernel::arch {

/* 位名用 PascalCase（S4.7.2）。 */
inline constexpr lib::u64 PteValid   = 1ull << 0;
inline constexpr lib::u64 PteRead    = 1ull << 1;
inline constexpr lib::u64 PteWrite   = 1ull << 2;
inline constexpr lib::u64 PteExecute = 1ull << 3;
inline constexpr lib::u64 PteUser    = 1ull << 4;
inline constexpr lib::u64 PteGlobal  = 1ull << 5;
inline constexpr lib::u64 PteAccessed = 1ull << 6;
inline constexpr lib::u64 PteDirty   = 1ull << 7;

inline constexpr lib::u64 PtePpnShift = 10;
inline constexpr lib::u64 PtePpnMask  = 0x0000'0FFF'FFFF'FF00ull;

/* 内核映射的两个常用组合（**与 boot.S 里的 0xEF / 0xE7 必须一致**）。 */
inline constexpr lib::u64 PteKernelRwx =
    PteValid | PteRead | PteWrite | PteExecute | PteGlobal | PteAccessed | PteDirty;   // 0xEF
inline constexpr lib::u64 PteKernelRw =
    PteValid | PteRead | PteWrite | PteGlobal | PteAccessed | PteDirty;                // 0xE7

/* 非叶 PTE：只有 Valid。**R/W/X 必须全为 0**，否则硬件会把它当叶。
 * （M0-3 之前的一次实测就栽在这条上：非叶 PTE 带了权限位。） */
inline constexpr lib::u64 PteTable = PteValid;

[[nodiscard]] constexpr lib::u64 make_leaf_pte(lib::u64 pa, lib::u64 flag_bits) noexcept
{
    return ((pa >> 12) << PtePpnShift) | flag_bits;
}

[[nodiscard]] constexpr lib::u64 make_table_pte(lib::u64 pa) noexcept
{
    return ((pa >> 12) << PtePpnShift) | PteTable;
}

[[nodiscard]] constexpr lib::u64 pte_pa(lib::u64 pte) noexcept
{
    return (pte & PtePpnMask) >> PtePpnShift << 12;
}

[[nodiscard]] constexpr bool pte_is_valid(lib::u64 pte) noexcept { return (pte & PteValid) != 0; }

/* 叶 = R/W/X 至少一个为 1（规范：全 0 则是指向下一级页表）。 */
[[nodiscard]] constexpr bool pte_is_leaf(lib::u64 pte) noexcept
{
    return (pte & (PteRead | PteWrite | PteExecute)) != 0;
}

/* 用户可访问（U=1）。这是 ADR-0011 §1.3 的判据：**用户映射必须 U=1，且只准在用户窗口内**。 */
[[nodiscard]] constexpr bool pte_is_user(lib::u64 pte) noexcept { return (pte & PteUser) != 0; }
[[nodiscard]] constexpr bool pte_is_writable(lib::u64 pte) noexcept
{
    return (pte & PteWrite) != 0;
}
[[nodiscard]] constexpr bool pte_is_executable(lib::u64 pte) noexcept
{
    return (pte & PteExecute) != 0;
}

/* ================= F2：纯粹性由 static_assert 证明 ================= */

static_assert(PteKernelRwx == 0xEF);        // 与 boot.S 的 `ori t3, t3, 0xEF` 一致
static_assert(PteKernelRw  == 0xE7);        // 与 boot.S 的 `li t3, 0xE7` 一致

// MMIO 窗口的 1 GiB 叶：PA 0 → 0xE7（这正是 boot.S 写进 root[256] 的值）
static_assert(make_leaf_pte(0, PteKernelRw) == 0xE7);
// 引导蹦床的 2 MiB 叶：PA 0x8020_0000 → 0x2008_00EF（boot.S 写进 l1_boot[1] 的值）
static_assert(make_leaf_pte(0x0000'0000'8020'0000ull, PteKernelRwx) == 0x2008'00EFull);

// 非叶：R/W/X 必须全 0
static_assert(!pte_is_leaf(PteTable));
static_assert(pte_is_valid(PteTable));
static_assert(pte_is_leaf(make_leaf_pte(0x1000, PteKernelRwx)));
static_assert(!pte_is_leaf(make_leaf_pte(0x1000, 3)) == false);   // R 位即叶

// 往返：pa → pte → pa
static_assert(pte_pa(make_leaf_pte(0x0000'0000'8020'0000ull, PteKernelRwx)) == 0x0000'0000'8020'0000ull);
static_assert(pte_pa(make_table_pte(0x0000'0000'8020'3000ull)) == 0x0000'0000'8020'3000ull);

// U 位
static_assert(!pte_is_user(PteKernelRwx));
static_assert( pte_is_user(PteKernelRwx | PteUser));

// 注意：当前实现**未**把 PPN 限制在 44 位内。PA 超过 2^56 时行为未定义（v1 的 PA 空间远小于此）

} // namespace kernel::arch

#endif
