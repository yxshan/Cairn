#ifndef KERNEL_VM_ADDR_HPP
#define KERNEL_VM_ADDR_HPP

/**
 * @brief vm：地址空间的划分 —— higher-half 布局的全部常量（参见 ADR-0011）。
 *
 * @resp    给出用户窗口、内核窗口、直映射与 MMIO 窗口的基址，用户地址空间的各段
 *          布局（镜像、蹦床页、栈、堆、mmap），以及物理地址到内核虚拟地址的换算。
 * @nonresp 不建映射、不改页表、不分配：本文件只有常量、constexpr 换算与断言，
 *          真正的映射由 `map`/`address_space` 做。
 * @onfail  没有运行期失败：越界的布局组合由 static_assert 在编译期拦下。
 *
 * @invariant 编译期断言把布局钉死：各段互不重叠、蹦床页夹在镜像上限与栈底之间、
 *            直映射的大页数放得进一张 L1 表、实测那份 busybox 装得进镜像上限。
 * @note 这些是 `vm` 的第一批接口，全部是纯核心：constexpr 求值，且由断言证明
 *       （参见 F1、F2 与 F13）。
 */

#include <kernel/arch/layout.hpp>   // vm → arch（S3.2 允许的方向）
#include <kernel/lib/types.hpp>

namespace kernel::vm {

/** @brief Sv39 的三段。上半天（内核）与下半天（用户）在 39 位 VA 里天然分开。 */
inline constexpr lib::u64 USER_BASE   = 0x0000'0000'0000'0000ull;
inline constexpr lib::u64 USER_LIMIT  = 0x0000'0040'0000'0000ull;   // 下半天 256 GiB
inline constexpr lib::u64 USER_SIZE   = 0x0000'0000'4000'0000ull;   // v1 实际只用 1 GiB

/** @brief 定义在 `arch`（链接脚本决定布局）；此处只是给 `vm` 的读者一个好记的名字。 */
inline constexpr lib::u64 MMIO_BASE   = arch::Mmio_base;
inline constexpr lib::u64 DIRECT_BASE = arch::Direct_base;

/** @brief 引导镜像的物理装载地址（OpenSBI 的 S 态入口）。 */
inline constexpr lib::u64 KERNEL_LMA  = 0x0000'0000'8020'0000ull;
/** @brief 内核运行的虚拟地址 = 直映射下的同一物理位置。 */
inline constexpr lib::u64 KERNEL_VMA  = DIRECT_BASE + KERNEL_LMA;

/** @brief 物理内存（QEMU virt，`-m $(RAM_MB)`；基址由 A10 独立复核）。
 *
 * ⚠️ 大小不是硬编码的：由构建系统用 `-DDSH_RAM_MB` 传进来，而同一个变量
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

/* ---- 用户地址空间的布局（参见 V8；按真实 busybox 的尺寸重排见 V14 与 B6）----
 * 全部落在用户窗口 `[0, USER_LIMIT)` 内，且互不重叠 —— 这是 `map` 的
 * 正向区间检查（参见 ADR-0011 §1.2）之外的第二层保险。
 *
 * 为什么必须重排（这是实测而不是预留，参见 t2 与 t3）：静态 busybox 的镜像末端是
 *   `0x10'50f8`（1.020 MiB），而旧布局把「镜像上限」与「用户栈基址」混成了
 *   同一个数（`USER_STACK_BASE = 0x2'0000` = 128 KiB），于是 `load_elf` 直接回
 *   `Image_overlaps_stack`、`execve` 返回 `-ENOEXEC`。这跟缺哪个系统调用无关，
 *   是"连第一条指令都到不了"的前置。
 *   重排之后：镜像上限（`USER_IMAGE_MAX` = 8 MiB）与栈基址（16 MiB）解耦，
 *   栈从 16 KiB 涨到 256 KiB（busybox 的 `sh` + musl + 递归下降解析器要深栈）。 */
inline constexpr lib::u64 USER_CODE_BASE   = 0x0000'0000'0001'0000ull;   // 64 KiB（与 busybox 默认链接基址一致）
inline constexpr lib::u64 USER_IMAGE_MAX   = 0x0000'0000'0080'0000ull;   // 8 MiB：单个映像的上限
inline constexpr lib::u64 USER_STACK_BASE  = 0x0000'0000'0100'0000ull;   // 16 MiB（栈底）
inline constexpr lib::u64 USER_STACK_PAGES = 64;                         // 256 KiB 栈
inline constexpr lib::u64 USER_HEAP_BASE   = 0x0000'0000'0200'0000ull;   // 32 MiB（brk 起点）
inline constexpr lib::u64 USER_HEAP_MAX    = 0x0000'0000'0400'0000ull;   // 64 MiB（brk 上限）
inline constexpr lib::u64 USER_MMAP_BASE   = 0x0000'0000'0800'0000ull;   // 128 MiB（mmap 起点）

/** @brief 信号返回蹦床页（B5 的 信号蹦床）。
 *
 * musl 在 riscv64 上没有用户态 `rt_sigreturn` 蹦床：`__libc_sigaction` 构造的
 * 内核结构里没有 `sa_restorer` 字段（实测：`lw a4,136(a5)` 读用户结构的 `sa_flags@136`，
 * 之后只把 handler/flags/mask 各 8 字节放到栈上，`li a3,8` 传 sigsetsize）
 *  处理器的返回地址只能由内核给。Linux 给的是 vDSO 里的 `__vdso_rt_sigreturn`，
 * 而本内核没有 vDSO  固定映射一页，内容是 `addi a7,zero,139; ecall`。 */
inline constexpr lib::u64 USER_TRAMPOLINE  = 0x0000'0000'00F0'0000ull;   // 15 MiB

/** @brief 蹦床两条指令的编码。写成常量是为了让 `vm` 与用户侧的判据引同一个数，
 * 而不是各自抄一遍机器码。 */
inline constexpr lib::u32 Trampoline_insn0 = 0x08B0'0893u;   // addi a7, zero, 139
inline constexpr lib::u32 Trampoline_insn1 = 0x0000'0073u;   // ecall

static_assert(USER_CODE_BASE < USER_IMAGE_MAX, "镜像必须有正的可用区间");
static_assert(USER_IMAGE_MAX <= USER_STACK_BASE, "镜像上限不得越过栈底");
/** @brief 蹦床页夹在"镜像上限"与"栈底"之间，两头都不许碰。 */
static_assert(USER_TRAMPOLINE >= USER_IMAGE_MAX, "蹦床页不得落进镜像区间");
static_assert(USER_TRAMPOLINE + PAGE_SIZE <= USER_STACK_BASE, "蹦床页不得越进栈");
static_assert(USER_STACK_BASE + USER_STACK_PAGES * PAGE_SIZE <= USER_HEAP_BASE, "栈与堆不得重叠");
static_assert(USER_HEAP_BASE < USER_HEAP_MAX, "堆区间必须非空");
static_assert(USER_HEAP_MAX < USER_MMAP_BASE, "堆与 mmap 区不得重叠");
static_assert(USER_MMAP_BASE < USER_LIMIT, "mmap 区必须在用户窗口内");
/**
 * @brief 直映射覆盖整个 RAM 所需的大页数，以及两条防漂移断言。
 *
 * 实测的那份 busybox 必须装得下（1,069,304 B，向上取整到 0x10'6000）：
 * 把这条写成断言之后，"布局改回去"这种事故会在编译期被抓住。
 */
static_assert(USER_IMAGE_MAX >= 0x10'6000ull, "8 MiB 的镜像上限必须装得下实测的 busybox");

/** @brief 直映射的覆盖范围必须装得下整个 RAM，而且它的页表项数必须放得进一张 L1 表。
 * 这两条是 `boot.S` 与这里唯一的防漂移机制 —— 改内存大小而忘了改 `boot.S`，
 * 症状是"访问直映射的高半段触发页错误"（M0-12 实测踩到）。 */
inline constexpr lib::u64 DIRECT_MAP_ENTRIES = RAM_SIZE / MEGA_SIZE;
static_assert(DIRECT_MAP_ENTRIES >= 1, "RAM 至少要有一个 2 MiB 大页");
static_assert(DIRECT_MAP_ENTRIES <= 512, "直映射的 2 MiB 大页数超过一张 L1 表（512 项）");

/** @brief 物理地址到内核可直接解引用的虚拟地址（参见 ADR-0011 §1.4）。
 * 这是 `dev` 的 DMA 与 `frame_kva` 的唯一出口。 */
[[nodiscard]] constexpr lib::u64 direct_kva(lib::u64 pa) noexcept { return DIRECT_BASE + pa; }

/** @brief 物理地址到 MMIO 窗口的虚拟地址。U=0，永不用于用户映射。 */
[[nodiscard]] constexpr lib::u64 mmio_kva(lib::u64 pa) noexcept { return MMIO_BASE + pa; }

/** @brief 用户映射的正向检查（参见 ADR-0011 §1.2）：va 必须落在用户窗口内。
 * `map` 用这一条取代原先"不在内核窗口就放行"的负向检查（R4 的根因修正）。 */
[[nodiscard]] constexpr bool in_user_window(lib::u64 va) noexcept
{
    return va >= USER_BASE && va < USER_BASE + USER_SIZE;
}

/* ---- 把地址窗口划分的三条结论钉成机器可查的断言（参见 ADR-0011）---- */

// ① 用户窗口在下半天，内核窗口在上半天：两者不可能重叠。
static_assert(USER_BASE + USER_SIZE <= USER_LIMIT);
static_assert(MMIO_BASE > USER_LIMIT);
static_assert(DIRECT_BASE > USER_LIMIT);

// ② 正向检查确实把内核地址挡在外面。
static_assert( in_user_window(0x0000'0000'0001'0000ull));
static_assert(!in_user_window(MMIO_BASE));
static_assert(!in_user_window(DIRECT_BASE));
static_assert(!in_user_window(KERNEL_VMA));

// ③ X12 的结构性消除：PLIC 的物理地址确实落在用户窗口的数值区间内，
//    但它只出现在 MMIO 窗口（上半天、U=0）。
//    用户若拿到 va = 0x0C00_0000，那映射的是某个 RAM 帧，永远不是 PLIC。
inline constexpr lib::u64 PLIC_PA = 0x0000'0000'0C00'0000ull;
static_assert( in_user_window(PLIC_PA));                     // 数值上在窗口内
static_assert(!in_user_window(mmio_kva(PLIC_PA)));           // 但它的内核映射不在
static_assert(mmio_kva(PLIC_PA) > USER_LIMIT);

// ④ 内核的 VMA 在直映射窗口内，且不再等于物理地址（higher-half 的直接后果）。
static_assert(KERNEL_VMA != KERNEL_LMA);
static_assert(direct_kva(RAM_BASE) == DIRECT_BASE + RAM_BASE);

} // namespace kernel::vm

#endif
