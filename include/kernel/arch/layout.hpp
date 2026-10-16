#ifndef KERNEL_ARCH_LAYOUT_HPP
#define KERNEL_ARCH_LAYOUT_HPP

/**
 * @brief arch：内核映像、地址窗口、引导期根页表与内嵌 initramfs 的位置。
 *
 * @resp    给出链接脚本确定下来的位置事实：两个地址窗口的基址、内核映像的物理起止、
 *          引导期根页表的物理地址，以及内嵌 initramfs 的起址与长度。
 * @nonresp 不做分配、不判断"哪些帧可以拿"：帧池属于 `vm` 的职责。本模块只提供输入 ——
 *          内核自己占的那一段必须被保留，这个"必须保留"由 `vm` 落实。
 * @onfail  全是链接期常量与链接器符号的读取，没有失败返回；
 *          符号若缺失是链接错误，而不是运行期错误。
 *
 * @note 数值与符号都来自链接脚本与 boot.S，所以这些"位置"归 arch；
 *       依赖方向是 `vm` 取用 `arch`，反方向不被允许（参见 S3.2）。
 */

#include <kernel/lib/types.hpp>

namespace kernel::arch {

/**
 * @brief 两个地址窗口的基址（属于 arch，因为它们由链接脚本决定）。
 *
 * @note `vm` 从本文件取这两个常量；依赖方向是 `vm` 指向 `arch`，
 *       反方向不被允许（参见 S3.2）。
 */
inline constexpr lib::u64 Direct_base = 0xFFFF'FFE0'0000'0000ull;   // RAM 直映射
inline constexpr lib::u64 Mmio_base   = 0xFFFF'FFC0'0000'0000ull;   // 设备 MMIO

/**
 * @brief 内核映像的起止物理地址（来自链接脚本的 `KERNEL_LMA` 与 `__kernel_end`）。
 *
 * @return 内核映像的物理起始地址 / 映像结束后的第一个字节的物理地址。
 * @warning higher-half 的经典陷阱：链接器符号给出的是虚拟地址（VMA），
 *          物理地址必须减去 `Direct_base`。初版漏了这一步，`kernel_end_pa()` 返回
 *          0xFFFF_FFE0_8020_B000，于是 `vm::init` 把整个帧池都当成了保留区
 *          （表现为 `free=0`，而 `reserve_range` 的钳位让它没有报错）。
 *          结论：物理内存管理要的永远是 PA，而链接器只给 VMA。
 */
[[nodiscard]] lib::u64 kernel_start_pa() noexcept;
[[nodiscard]] lib::u64 kernel_end_pa() noexcept;

/**
 * @brief 引导期根页表（`boot.S` 建的那张 `boot_root_pt`）的物理地址。
 *
 * @return 当前 `satp` 指向的那张页表的物理地址。
 * @note 为什么需要它：`vm` 要把"当前地址空间"当成对象来操作，就必须知道它的根在哪。
 */
[[nodiscard]] lib::u64 boot_root_pa() noexcept;

/**
 * @brief 内嵌 initramfs（CPIO newc 归档，由 `tools/mkcpio.py` 生成）的起址与长度。
 *
 * @return 归档在内存中的起始地址 / 归档字节数。
 * @note 内核只把它当数据：`fs` 模块在它上面做只读查找，不做任何写入。
 * @warning 用户程序只从这里来：内嵌归档取代了早期"内核里按名字硬编码的程序表"
 *          （参见 V11）。
 */
[[nodiscard]] const lib::u8* initramfs_begin() noexcept;
[[nodiscard]] lib::usize     initramfs_size() noexcept;

} // namespace kernel::arch

#endif
