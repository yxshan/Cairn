#ifndef KERNEL_ARCH_MEM_HPP
#define KERNEL_ARCH_MEM_HPP

/* arch：**物理内存与任意虚拟地址的访问原语**。
 *
 * 为什么这些必须在这里（而不是 `vm`）：
 *   · 把物理地址变成可解引用的指针，需要 `reinterpret_cast`；
 *   · 而 **ADR-0015 §1.5 把它限死在 `src/arch/`**（`tools/gates.py` 的 C4 检查强制）。
 *   ⇒ 于是"页表内存的读写""按 VA 读写一个字"这些**唯一的落点**就在本模块，
 *     上层（`vm`）只描述"要做什么"，不碰指针。
 *
 * 方向：`vm → arch`（S3.2 允许）。arch 不知道任何对象语义。*/

#include <kernel/lib/types.hpp>

namespace kernel::arch {

inline constexpr lib::usize Pte_per_table = 512;   // 4 KiB / 8 B

/* 页表项的内存访问。`table_pa` 是页表帧的**物理地址**，经直映射窗口访问。 */
[[nodiscard]] lib::u64 pte_load(lib::u64 table_pa, lib::usize index) noexcept;
void pte_store(lib::u64 table_pa, lib::usize index, lib::u64 value) noexcept;

/* 把一整张页表清零（新建页表时用）。 */
void pte_table_zero(lib::u64 table_pa) noexcept;

/* 按**虚拟地址**读写一个字。用于验证映射真的生效（V4 的 L2 判据）。 */
void store_u64(lib::u64 va, lib::u64 value) noexcept;
[[nodiscard]] lib::u64 load_u64(lib::u64 va) noexcept;

/* ★ 读当前的栈指针。**唯一的用途是"内核栈水位自检"**（`syscall::exec_into`）：
 *   `execve` 是最深的调用链；若 `sp` 落到本进程 trap 栈的下界之下，接下来每一次
 *   压栈都会**静默**改写物理相邻的帧（可能是别人的页表）。读 `sp` 只能用汇编，
 *   而汇编只允许出现在 `arch`（ADR-0015），所以它在这里。 */
[[nodiscard]] lib::u64 read_sp() noexcept;

/* 普通内存的小宽度存取（构造 virtqueue 描述符要用）。
 * 与 MMIO 的区别：这些走**可缓存**的普通内存，只经过直映射窗口。 */
void store_u8(lib::u64 va, lib::u8 v) noexcept;
void store_u16(lib::u64 va, lib::u16 v) noexcept;
void store_u32(lib::u64 va, lib::u32 v) noexcept;
[[nodiscard]] lib::u8  load_u8(lib::u64 va) noexcept;
[[nodiscard]] lib::u16 load_u16(lib::u64 va) noexcept;
[[nodiscard]] lib::u32 load_u32(lib::u64 va) noexcept;

/* 设备 DMA 前后的内存屏障（`fence rw,rw`）。
 * 少了它，编译器/CPU 可能把"写描述符"与"写 avail->idx"重排 —— 设备就会读到半个队列。 */
void fence_rw() noexcept;

/* MMIO 的读写。设备寄存器都在 `MMIO_BASE` 那一段里，访问它需要
 * `reinterpret_cast` ⇒ 只能在这里（ADR-0015 §1.5）。 */
[[nodiscard]] lib::u32 mmio_read32(lib::u64 va) noexcept;
[[nodiscard]] lib::u64 mmio_read64(lib::u64 va) noexcept;
void mmio_write32(lib::u64 va, lib::u32 v) noexcept;

/* 指令缓存刷新（`fence.i`）。
 * **把代码写进内存之后再执行它，必须做一次** —— 否则取到的可能是指令缓存里的旧内容。
 * A5 的结论：内核侧靠 `fence.i`（`riscv_flush_icache` 那类系统调用用不上）。 */
void fence_i() noexcept;

/* 从**用户地址**读 `n` 字节到内核缓冲。`SUM` 的开关由本函数负责 ——
 * 它是 arch 的机制，上层（`syscall`）不该自己动 `sstatus`。 */
void copy_from_user(void* dst, lib::u64 uva, lib::usize n) noexcept;

/* 反向：把内核缓冲写进**用户地址**（`wait4` 回写退出状态要用）。 */
void copy_to_user(lib::u64 uva, const void* src, lib::usize n) noexcept;

/* 物理帧 → 物理帧的整页对拷（`fork` 复制用户页要用）。 */
void copy_page_pa(lib::u64 dst_pa, lib::u64 src_pa) noexcept;

/* 把一整页清零（装载 ELF 的 `.bss` 尾要用）。 */
void zero_page_pa(lib::u64 pa) noexcept;

/* 把 \`n\` 字节从内核内存复制到物理地址 \`pa\`（经直映射）。装用户程序要用。 */
void copy_to_pa(lib::u64 pa, const lib::u8* src, lib::usize n) noexcept;

/* 函数地址 → 整数。布置"执行体的初始栈"时要把入口铺到栈上，
 * 而函数指针转整数同样需要 `reinterpret_cast` ⇒ 只能在这里。 */
[[nodiscard]] lib::u64 fn_addr(void (*fn)()) noexcept;

/* SV39 的 `satp` 装入（`vm` 决定"装哪张表"，`arch` 执行装入）。 */
void install_satp(lib::u64 root_pa) noexcept;

/* `sstatus.SUM`：允许 S 模式访问 U=1 的页。
 * v1 只在**验收测试**里临时打开，用来证明用户映射也可读写；
 * 正常运行路径不开（否则内核就能越过 U 位）。 */
void set_sum(bool enabled) noexcept;

} // namespace kernel::arch

#endif
