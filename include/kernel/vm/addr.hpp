#ifndef KERNEL_VM_ADDR_HPP
#define KERNEL_VM_ADDR_HPP

/* vm：地址空间的划分（ADR-0011 —— higher-half）。
 *
 * 这是 `vm` 的第一批接口，全部是**纯核心**（constexpr，F1/F2/F13）。*/

#include <kernel/arch/layout.hpp>   // vm → arch（S3.2 允许的方向）
#include <kernel/lib/types.hpp>

namespace kernel::vm {

/* Sv39 的三段。上半天（内核）与下半天（用户）在 39 位 VA 里天然分开。 */
inline constexpr lib::u64 USER_BASE   = 0x0000'0000'0000'0000ull;
inline constexpr lib::u64 USER_LIMIT  = 0x0000'0040'0000'0000ull;   // 下半天 256 GiB
inline constexpr lib::u64 USER_SIZE   = 0x0000'0000'4000'0000ull;   // v1 实际只用 1 GiB

/* 定义在 `arch`（链接脚本决定布局）；此处只是给 `vm` 的读者一个好记的名字。 */
inline constexpr lib::u64 MMIO_BASE   = arch::Mmio_base;
inline constexpr lib::u64 DIRECT_BASE = arch::Direct_base;

/* 引导镜像的物理装载地址（OpenSBI 的 S 态入口）。 */
inline constexpr lib::u64 KERNEL_LMA  = 0x0000'0000'8020'0000ull;
/* 内核运行的虚拟地址 = 直映射下的同一物理位置。 */
inline constexpr lib::u64 KERNEL_VMA  = DIRECT_BASE + KERNEL_LMA;

/* 物理内存（QEMU virt，`-m $(RAM_MB)`；基址由 A10 独立复核）。
 *
 * ⚠️ **大小不是硬编码的**：由构建系统用 `-DDSH_RAM_MB` 传进来，而**同一个变量**
 *    也喂给 QEMU 的 `-m`。这样"内核以为有多少内存"与"机器真有多少内存"
 *    不可能漂移 —— v1 还没有解析设备树的 `/memory`，所以这是一条必要的临时约束。 */
#ifndef DSH_RAM_MB
#error "DSH_RAM_MB 必须由构建系统定义（与 QEMU 的 -m 取同一个值）"
#endif
inline constexpr lib::u64 RAM_BASE   = 0x0000'0000'8000'0000ull;
inline constexpr lib::u64 RAM_SIZE   =
    static_cast<lib::u64>(DSH_RAM_MB) * 1024ull * 1024ull;

inline constexpr lib::u64 PAGE_SHIFT = 12;
inline constexpr lib::u64 PAGE_SIZE  = 1ull << PAGE_SHIFT;
inline constexpr lib::u64 MEGA_SHIFT = 21;
inline constexpr lib::u64 MEGA_SIZE  = 1ull << MEGA_SHIFT;
inline constexpr lib::u64 GIGA_SHIFT = 30;
inline constexpr lib::u64 GIGA_SIZE  = 1ull << GIGA_SHIFT;

/* ---- 用户地址空间的布局（V8 起）----
 * 全部落在用户窗口 `[0, USER_LIMIT)` 内，且互不重叠 —— 这是 `map` 的
 * **正向**区间检查（ADR-0011 §1.2）之外的第二层保险。 */
inline constexpr lib::u64 USER_CODE_BASE  = 0x0000'0000'0001'0000ull;   // 64 KiB
inline constexpr lib::u64 USER_STACK_BASE = 0x0000'0000'0002'0000ull;   // 128 KiB
inline constexpr lib::u64 USER_STACK_PAGES= 4;                          // 16 KiB 栈
inline constexpr lib::u64 USER_HEAP_BASE  = 0x0000'0000'0010'0000ull;   // 1 MiB（brk 起点）
inline constexpr lib::u64 USER_HEAP_MAX   = 0x0000'0000'0040'0000ull;   // 4 MiB（brk 上限）
inline constexpr lib::u64 USER_MMAP_BASE  = 0x0000'0000'0100'0000ull;   // 16 MiB（mmap 起点）

static_assert(USER_CODE_BASE < USER_STACK_BASE, "用户区不得重叠");
static_assert(USER_STACK_BASE + USER_STACK_PAGES * PAGE_SIZE <= USER_HEAP_BASE, "栈与堆不得重叠");
static_assert(USER_HEAP_MAX < USER_MMAP_BASE, "堆与 mmap 区不得重叠");
static_assert(USER_MMAP_BASE < USER_LIMIT, "mmap 区必须在用户窗口内");

/* 直映射的覆盖范围必须**装得下整个 RAM**，而且它的页表项数必须放得进一张 L1 表。
 * 这两条是 `boot.S` 与这里唯一的防漂移机制 —— 改内存大小而忘了改 `boot.S`，
 * 症状是"访问直映射的高半段触发页错误"（M0-12 实测踩到）。 */
inline constexpr lib::u64 DIRECT_MAP_ENTRIES = RAM_SIZE / MEGA_SIZE;
static_assert(DIRECT_MAP_ENTRIES >= 1, "RAM 至少要有一个 2 MiB 大页");
static_assert(DIRECT_MAP_ENTRIES <= 512, "直映射的 2 MiB 大页数超过一张 L1 表（512 项）");

/* 物理地址 → 内核可直接解引用的虚拟地址（ADR-0011 §1.4）。
 * 这是 `dev` 的 DMA 与 `frame_kva` 的唯一出口。 */
[[nodiscard]] constexpr lib::u64 direct_kva(lib::u64 pa) noexcept { return DIRECT_BASE + pa; }

/* 物理地址 → MMIO 窗口的虚拟地址。**U=0，永不用于用户映射。** */
[[nodiscard]] constexpr lib::u64 mmio_kva(lib::u64 pa) noexcept { return MMIO_BASE + pa; }

/* ADR-0011 §1.2 的**正向**检查：用户映射的 va 必须落在用户窗口内。
 * `map` 用这一条取代原先"不在内核窗口就放行"的负向检查（R4 的根因修正）。 */
[[nodiscard]] constexpr bool in_user_window(lib::u64 va) noexcept
{
    return va >= USER_BASE && va < USER_BASE + USER_SIZE;
}

/* ---- 把 ADR-0011 的三条结论钉成机器可查的断言 ---- */

// ① 用户窗口在下半天，内核窗口在上半天：两者不可能重叠。
static_assert(USER_BASE + USER_SIZE <= USER_LIMIT);
static_assert(MMIO_BASE > USER_LIMIT);
static_assert(DIRECT_BASE > USER_LIMIT);

// ② 正向检查确实把内核地址挡在外面。
static_assert( in_user_window(0x0000'0000'0001'0000ull));
static_assert(!in_user_window(MMIO_BASE));
static_assert(!in_user_window(DIRECT_BASE));
static_assert(!in_user_window(KERNEL_VMA));

// ③ **X12 的结构性消除**：PLIC 的**物理**地址确实落在用户窗口的数值区间内，
//    但它只出现在 MMIO 窗口（上半天、U=0）。
//    用户若拿到 va = 0x0C00_0000，那映射的是某个 RAM 帧，**永远不是 PLIC**。
inline constexpr lib::u64 PLIC_PA = 0x0000'0000'0C00'0000ull;
static_assert( in_user_window(PLIC_PA));                     // 数值上在窗口内
static_assert(!in_user_window(mmio_kva(PLIC_PA)));           // 但它的内核映射不在
static_assert(mmio_kva(PLIC_PA) > USER_LIMIT);

// ④ 内核的 VMA 在直映射窗口内，且不再等于物理地址（higher-half 的直接后果）。
static_assert(KERNEL_VMA != KERNEL_LMA);
static_assert(direct_kva(RAM_BASE) == DIRECT_BASE + RAM_BASE);

} // namespace kernel::vm

#endif
