#ifndef KERNEL_ARCH_RISCV64_PTE_HPP
#define KERNEL_ARCH_RISCV64_PTE_HPP

/**
 * @brief arch：Sv39 的页表项位域与构造（页表硬件操作）。
 *
 * @resp    定义 PTE 的位名、PPN 的位移与掩码、内核映射的两个常用组合，以及
 *          叶 / 表 / 有效 / 用户 / 可写 / 可执行这些纯谓词与 PTE 构造函数。
 * @nonresp 不决定"映射什么、映射到哪一级"：那是 `vm` 的事。本模块只知道 PTE 长什么样，
 *          不查页表、不遍历地址、不做权限判定。
 * @onfail  全是 constexpr 的位运算，没有运行期失败路径；非法组合由 static_assert
 *          在编译期拦下。
 *
 * @warning 引导期页表由 `boot.S` 用硬编码的立即数建立（汇编读不到本头文件）。
 *          两者的同步不靠人记，而靠引导后的交叉核对：`boot_seq.cpp` 会把汇编建出来的
 *          PTE 与本文件算出来的值逐一比对。定义一改，那次核对就会失败 ——
 *          这是本文件唯一防漂移的机制，别删。
 * @see S3.1
 */

#include <kernel/lib/types.hpp>

namespace kernel::arch {

/* 位名用 PascalCase（参见 S4.7.2）：位域常量比函数更常被读，所以统一成这一种写法。 */
inline constexpr lib::u64 PteValid   = 1ull << 0;
inline constexpr lib::u64 PteRead    = 1ull << 1;
inline constexpr lib::u64 PteWrite   = 1ull << 2;
inline constexpr lib::u64 PteExecute = 1ull << 3;
inline constexpr lib::u64 PteUser    = 1ull << 4;
inline constexpr lib::u64 PteGlobal  = 1ull << 5;
inline constexpr lib::u64 PteAccessed = 1ull << 6;
inline constexpr lib::u64 PteDirty   = 1ull << 7;

/* PPN 域的位置：PTE 里存的是页号，从第 10 位开始，共 44 位。 */
inline constexpr lib::u64 PtePpnShift = 10;
inline constexpr lib::u64 PtePpnMask  = 0x0000'0FFF'FFFF'FF00ull;

/* 内核映射的两个常用组合（与 boot.S 里的 0xEF / 0xE7 必须一致）。 */
inline constexpr lib::u64 PteKernelRwx =
    PteValid | PteRead | PteWrite | PteExecute | PteGlobal | PteAccessed | PteDirty;   // 0xEF
inline constexpr lib::u64 PteKernelRw =
    PteValid | PteRead | PteWrite | PteGlobal | PteAccessed | PteDirty;                // 0xE7

/* 非叶 PTE：只有 Valid。R/W/X 必须全为 0，否则硬件会把它当叶。
 * （M0-3 之前的一次实测就栽在这条上：非叶 PTE 带了权限位。） */
inline constexpr lib::u64 PteTable = PteValid;

/**
 * @brief 构造一个叶页表项。
 * @param[in] pa        页帧的物理地址。
 * @param[in] flag_bits 要附上的权限位组合（如 `PteKernelRwx`）。
 * @return 可直接写进页表的 PTE 值。
 * @note 为什么先右移 12 位：PTE 的 PPN 域存页号，不是字节地址；不丢掉页内偏移，
 *       它就会混进 PPN 域里。
 */
[[nodiscard]] constexpr lib::u64 make_leaf_pte(lib::u64 pa, lib::u64 flag_bits) noexcept
{
    return ((pa >> 12) << PtePpnShift) | flag_bits;
}

/**
 * @brief 构造一个非叶页表项（指向下一级页表）。
 * @param[in] pa 下一级页表帧的物理地址。
 * @return 只带 Valid 的 PTE 值。
 */
[[nodiscard]] constexpr lib::u64 make_table_pte(lib::u64 pa) noexcept
{
    return ((pa >> 12) << PtePpnShift) | PteTable;
}

/**
 * @brief 从 PTE 取回它指向的物理地址。
 * @param[in] pte 页表项原值。
 * @return 页帧物理地址（低 12 位为 0）。
 */
[[nodiscard]] constexpr lib::u64 pte_pa(lib::u64 pte) noexcept
{
    return (pte & PtePpnMask) >> PtePpnShift << 12;
}

/**
 * @brief 该页表项是否有效（V=1）。
 */
[[nodiscard]] constexpr bool pte_is_valid(lib::u64 pte) noexcept { return (pte & PteValid) != 0; }

/**
 * @brief 该页表项是不是叶（R/W/X 至少一个为 1）。
 * @note 规范的判据就是 R/W/X：全 0 则表示指向下一级页表，此时权限位不表示权限。
 */
[[nodiscard]] constexpr bool pte_is_leaf(lib::u64 pte) noexcept
{
    return (pte & (PteRead | PteWrite | PteExecute)) != 0;
}

/* 用户可访问（U=1）。判据见 ADR-0011 §1.3（参见之）：用户映射必须 U=1，
 * 且只准在用户窗口内。 */
[[nodiscard]] constexpr bool pte_is_user(lib::u64 pte) noexcept { return (pte & PteUser) != 0; }
[[nodiscard]] constexpr bool pte_is_writable(lib::u64 pte) noexcept
{
    return (pte & PteWrite) != 0;
}
[[nodiscard]] constexpr bool pte_is_executable(lib::u64 pte) noexcept
{
    return (pte & PteExecute) != 0;
}

/* ============ 参见 F2：纯粹性由 static_assert 证明 ============ */

static_assert(PteKernelRwx == 0xEF);        // 与 boot.S 的 `ori t3, t3, 0xEF` 一致
static_assert(PteKernelRw  == 0xE7);        // 与 boot.S 的 `li t3, 0xE7` 一致

// MMIO 窗口的 1 GiB 叶：PA 0 得到 0xE7（这正是 boot.S 写进 root[256] 的值）
static_assert(make_leaf_pte(0, PteKernelRw) == 0xE7);
// 引导蹦床的 2 MiB 叶：PA 0x8020_0000 得到 0x2008_00EF（boot.S 写进 l1_boot[1] 的值）
static_assert(make_leaf_pte(0x0000'0000'8020'0000ull, PteKernelRwx) == 0x2008'00EFull);

// 非叶：R/W/X 必须全 0
static_assert(!pte_is_leaf(PteTable));
static_assert(pte_is_valid(PteTable));
static_assert(pte_is_leaf(make_leaf_pte(0x1000, PteKernelRwx)));
static_assert(!pte_is_leaf(make_leaf_pte(0x1000, 3)) == false);   // R 位即叶

// 往返：pa 到 pte 再回到 pa
static_assert(pte_pa(make_leaf_pte(0x0000'0000'8020'0000ull, PteKernelRwx)) == 0x0000'0000'8020'0000ull);
static_assert(pte_pa(make_table_pte(0x0000'0000'8020'3000ull)) == 0x0000'0000'8020'3000ull);

// U 位
static_assert(!pte_is_user(PteKernelRwx));
static_assert( pte_is_user(PteKernelRwx | PteUser));

// 注意：当前实现未把 PPN 限制在 44 位内。PA 超过 2^56 时行为未定义（v1 的 PA 空间远小于此）

} // namespace kernel::arch

#endif
