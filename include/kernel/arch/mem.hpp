#ifndef KERNEL_ARCH_MEM_HPP
#define KERNEL_ARCH_MEM_HPP

/**
 * @brief arch：物理内存与任意虚拟地址的访问原语。
 *
 * @resp    把物理地址变成可解引用的指针，并在此之上提供全部存取原语：
 *          页表字读写、普通内存的 1/2/4/8 字节存取、MMIO 寄存器读写、
 *          内核与用户地址之间的拷贝、物理页对拷与清零、内存与指令缓存屏障、
 *          装入 satp、开关 sstatus.SUM，以及读当前栈指针。
 * @nonresp 不知道任何对象语义：什么是帧、什么是地址空间由 `vm` 定义，本模块只认裸地址。
 *          也不判断地址合法性、不做权限判定、不分配内存。
 * @onfail  没有失败返回：地址不对就是硬件异常或未定义行为，本模块不做检查 ——
 *          合法性由调用方（`vm` / `syscall`）先行保证。
 *
 * @note 为什么这些必须在这里而不是 `vm`：把物理地址变成可解引用的指针需要
 *       `reinterpret_cast`，而它被限死在 `src/arch/`（参见 C4 检查，它由 `tools/gates.py` 强制执行；
 *       条款见 ADR-0015 §1.5，参见之）。
 *       于是"页表内存的读写""按 VA 读写一个字"唯一的落点就是本模块，
 *       上层只描述"要做什么"，不碰指针。
 * @note 依赖方向是 `vm` 指向 `arch`，反方向不被允许（参见 S3.2）。
 */

#include <kernel/lib/types.hpp>

namespace kernel::arch {

inline constexpr lib::usize Pte_per_table = 512;   // 4 KiB / 8 B

/**
 * @brief 读写一张页表里的第 `index` 个页表项。
 *
 * @param[in] table_pa 页表帧的物理地址。
 * @param[in] index    页表项下标（0..Pte_per_table-1）。
 * @param[in] value    要写入的页表项原值。
 * @return 该页表项的当前值（未做任何位域解释）。
 * @pre   `table_pa` 指向一张已清零或已建好的页表帧；`index` 在范围内。
 * @note  为什么能直接解引用：页表帧在直映射窗口里有等价虚拟地址，
 *        这条路径也是内核唯一能碰页表内存的地方。
 */
[[nodiscard]] lib::u64 pte_load(lib::u64 table_pa, lib::usize index) noexcept;
void pte_store(lib::u64 table_pa, lib::usize index, lib::u64 value) noexcept;

/**
 * @brief 把一整张页表清零（新建页表时用）。
 * @param[in] table_pa 页表帧的物理地址。
 * @post 该帧的 4 KiB 全为 0，即所有页表项都无效。
 */
void pte_table_zero(lib::u64 table_pa) noexcept;

/**
 * @brief 按虚拟地址读写一个字（8 字节）。
 *
 * @param[in] va    目标虚拟地址；必须是当前页表下已映射、且可写的普通内存。
 * @param[in] value 要写入的值。
 * @return 该地址处的 8 字节。
 * @note 用途是验证映射真的生效（参见 V4 的 L2 判据）：它是"绕过 C++ 类型系统、
 *       直接按地址看一眼"的那条通路。
 */
void store_u64(lib::u64 va, lib::u64 value) noexcept;
[[nodiscard]] lib::u64 load_u64(lib::u64 va) noexcept;

/**
 * @brief 读当前的栈指针。
 * @return 读那一刻的 `sp` 值。
 * @note 唯一的用途是"内核栈水位自检"（`syscall::exec_into`）：`execve` 是最深的调用链；
 *       若 `sp` 落到本进程 trap 栈的下界之下，接下来每一次压栈都会静默改写物理相邻的
 *       帧（可能是别人的页表）。读 `sp` 只能用汇编，而汇编只允许出现在 `arch`
 *       （参见 ADR-0015），所以它在这里。
 * @warning 读到的值只在调用瞬间有效，调用返回后 `sp` 已经变了。
 */
[[nodiscard]] lib::u64 read_sp() noexcept;

/**
 * @brief 普通内存的小宽度存取（构造 virtqueue 描述符要用）。
 *
 * @param[in] va 目标虚拟地址。
 * @param[in] v  要写入的值。
 * @return 该地址处的 1/2/4 字节。
 * @note 与 MMIO 的区别：这些走可缓存的普通内存，只经过直映射窗口，
 *       因此没有"读一次就产生一次设备副作用"的语义。
 */
void store_u8(lib::u64 va, lib::u8 v) noexcept;
void store_u16(lib::u64 va, lib::u16 v) noexcept;
void store_u32(lib::u64 va, lib::u32 v) noexcept;
[[nodiscard]] lib::u8  load_u8(lib::u64 va) noexcept;
[[nodiscard]] lib::u16 load_u16(lib::u64 va) noexcept;
[[nodiscard]] lib::u32 load_u32(lib::u64 va) noexcept;

/**
 * @brief 设备 DMA 前后的内存屏障（`fence rw, rw`）。
 *
 * @post 本调用之前的访存在本调用之后对其它 hart 与设备可见。
 * @note 少了它，编译器或 CPU 可能把"写描述符"与"写 avail->idx"重排 ——
 *       设备就会读到半个队列。
 */
void fence_rw() noexcept;

/** @brief 对内存访问和 MMIO 访问同时排序（`fence iorw, iorw`）。 */
void fence_io() noexcept;

/**
 * @brief MMIO 的读写。
 *
 * 设备寄存器都落在 MMIO 窗口那一段里，访问它需要把整数地址 reinterpret_cast 成
 * volatile 指针 —— 而这类转换被限死在 `src/arch/`，因此这几个入口只能在这里。
 * @see ADR-0015 第 1.5 节
 *
 * @param[in] va 设备寄存器地址（落在 `Mmio_base` 那一段里）。
 * @param[in] v  要写入寄存器的值。
 * @return 寄存器当前值。
 * @warning 访问设备寄存器会触发设备副作用，因此这些访问是 volatile 的、不可省略；
 *          地址必须落在 MMIO 窗口内，否则是未定义行为。
 */
[[nodiscard]] lib::u8 mmio_read8(lib::u64 va) noexcept;
[[nodiscard]] lib::u32 mmio_read32(lib::u64 va) noexcept;
[[nodiscard]] lib::u64 mmio_read64(lib::u64 va) noexcept;
void mmio_write32(lib::u64 va, lib::u32 v) noexcept;

/**
 * @brief 指令缓存刷新（`fence.i`）。
 *
 * @post 本调用之前写入内存的指令字节，对后续取指可见。
 * @note 为什么必须做：把代码写进内存之后再执行它，若不刷新，取到的可能是指令缓存里的
 *       旧内容。A5 的结论是内核侧靠 `fence.i`（`riscv_flush_icache` 那类系统调用
 *       用不上）。
 */
void fence_i() noexcept;

/**
 * @brief 从用户地址读 `n` 字节到内核缓冲。
 *
 * @param[out] dst 内核侧目标缓冲。
 * @param[in]  uva 用户侧源地址。
 * @param[in]  n   字节数。
 * @pre   `uva` 所在页在当前页表下是 U=1 且已映射，否则触发缺页。
 * @note  `sstatus.SUM` 的开关由本函数负责 —— 它是 arch 的机制，上层（`syscall`）
 *        不该自己动 `sstatus`。函数会先记住原来的 SUM 值，只在原本没开的时候打开，
 *        返回前恢复原值：无条件清零会把调用者自己开着的 SUM 关掉。
 */
void copy_from_user(void* dst, lib::u64 uva, lib::usize n) noexcept;

/**
 * @brief 把内核缓冲写进用户地址（`wait4` 回写退出状态要用，参见 S5.3 的系统调用清单）。
 *
 * @param[in] uva 用户侧目标地址（同 `copy_from_user` 的页属性要求）。
 * @param[in] src 内核侧源缓冲。
 * @param[in] n   字节数。
 * @note  SUM 的处理与 `copy_from_user` 相同：只做临时打开并在返回前恢复。
 */
void copy_to_user(lib::u64 uva, const void* src, lib::usize n) noexcept;

/**
 * @brief 物理帧到物理帧的整页对拷（`fork` 复制用户页要用）。
 * @param[in] dst_pa 目标帧物理地址。
 * @param[in] src_pa 源帧物理地址。
 * @pre  两个地址都必须是有效的帧起始地址（页对齐）。
 */
void copy_page_pa(lib::u64 dst_pa, lib::u64 src_pa) noexcept;

/**
 * @brief 把一整页清零（装载 ELF 的 `.bss` 尾要用）。
 * @param[in] pa 帧的物理地址。
 * @post 该帧 4 KiB 全为 0。
 */
void zero_page_pa(lib::u64 pa) noexcept;

/**
 * @brief 把内核内存的 `n` 字节复制到物理地址 `pa`（经直映射）。装用户程序要用。
 * @param[in] pa  目标物理地址（页对齐）。
 * @param[in] src 内核侧源缓冲。
 * @param[in] n   字节数。
 */
void copy_to_pa(lib::u64 pa, const lib::u8* src, lib::usize n) noexcept;

/**
 * @brief 函数地址转整数。
 * @param[in] fn 非空函数指针。
 * @return 该函数的入口地址。
 * @note 为什么需要它：布置"执行体的初始栈"时要把入口铺到栈上，
 *       而函数指针转整数同样需要 `reinterpret_cast`（参见 ADR-0015），
 *       所以只能在这里。
 */
[[nodiscard]] lib::u64 fn_addr(void (*fn)()) noexcept;

/**
 * @brief 装入 Sv39 的 `satp`。
 * @param[in] root_pa 页表根帧的物理地址。
 * @post 当前页表已切换，且 TLB 已全量刷新。
 * @note 为什么必须紧接着刷 TLB：写入 `satp` 本身不会让 TLB 里缓存的旧映射失效，
 *       不刷就可能继续用旧页表的翻译结果。
 * @note `vm` 决定"装哪张表"，`arch` 执行装入。
 * @warning 装入的页表必须已包含当前执行流的映射，否则本函数返回后的取指就会缺页。
 */
void install_satp(lib::u64 root_pa) noexcept;

/**
 * @brief 开关 `sstatus.SUM`：允许 S 模式访问 U=1 的页。
 * @param[in] enabled true 打开，false 关闭。
 * @note v1 只在验收测试里临时打开，用来证明用户映射也可读写；
 *       正常运行路径不开（否则内核就能越过 U 位）。
 */
void set_sum(bool enabled) noexcept;

} // namespace kernel::arch

#endif
