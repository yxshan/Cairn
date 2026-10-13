#ifndef KERNEL_ARCH_LAYOUT_HPP
#define KERNEL_ARCH_LAYOUT_HPP

/* arch：内核映像在物理内存中的位置。
 *
 * 这是 `vm` 判断"哪些帧可以拿"的输入之一 —— 内核自己占的那一段必须保留。*/

#include <kernel/lib/types.hpp>

namespace kernel::arch {

/* ---- 地址窗口的基址（**属于 arch**，因为它们由链接脚本决定） ----
 *
 * `vm` 从本文件取这两个常量（S3.2 的方向是 `vm → arch`；反方向不被允许）。 */
inline constexpr lib::u64 Direct_base = 0xFFFF'FFE0'0000'0000ull;   // RAM 直映射
inline constexpr lib::u64 Mmio_base   = 0xFFFF'FFC0'0000'0000ull;   // 设备 MMIO

/* 内核映像的起止**物理地址**（来自链接脚本的 `KERNEL_LMA` 与 `__kernel_end`）。
 *
 * ⚠️ **higher-half 的经典陷阱**：链接器符号给出的是**虚拟地址（VMA）**，
 *    物理地址必须减去 `Direct_base`。初版漏了这一步，`kernel_end_pa()` 返回
 *    0xFFFF_FFE0_8020_B000，于是 `vm::init` 把**整个帧池**都当成了保留区
 *    （表现为 `free=0`，而 `reserve_range` 的钳位让它没有报错）。
 *    ⇒ 物理内存管理要的永远是 **PA**，而链接器只给 VMA。 */
[[nodiscard]] lib::u64 kernel_start_pa() noexcept;
[[nodiscard]] lib::u64 kernel_end_pa() noexcept;

/* 引导期根页表（`boot.S` 建的 `boot_root_pt`）的**物理地址**。
 * 它是当前 `satp` 指向的那张表 —— `vm` 需要它才能把"当前地址空间"当对象来操作。 */
[[nodiscard]] lib::u64 boot_root_pa() noexcept;

/* 内嵌的 **initramfs**（CPIO newc 归档，由 `tools/mkcpio.py` 生成）。
 * 内核只把它当**数据** —— `fs` 模块在它上面做只读查找。
 * ⚠️ 用户程序**只从这里来**（V11 起不再有"内核里按名字硬编码的程序表"）。 */
[[nodiscard]] const lib::u8* initramfs_begin() noexcept;
[[nodiscard]] lib::usize     initramfs_size() noexcept;

} // namespace kernel::arch

#endif
