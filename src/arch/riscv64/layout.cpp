#include <kernel/arch/layout.hpp>

/**
 * @brief arch：内核映像与 initramfs 在物理内存里的位置。
 *
 * @resp   给出内核映像的起止物理地址、引导根页表的物理地址、以及内嵌 initramfs 的
 *         起止指针；这些是 vm 判断"哪些帧可以拿"与"当前地址空间是谁"的输入。
 * @nonresp 不决定内存布局本身（布局由 linker.ld 与引导期建表固定），不做任何分配，
 *         也不解析 initramfs 的内容（那是 fs 的事）。
 * @onfail 本文件全是"把链接期常量或符号翻译成物理地址"的纯读操作，没有失败路径；
 *         唯一的风险是忘了减直映射基址（见下），那会静默毁掉帧池。
 *
 * @note ADR-0015 §1.5 登记的唯一 reinterpret_cast 豁免点（参见
 *       docs/adr/0015-模块表与门禁的补全.md）：只有这里需要把"链接器给的符号地址"
 *       变成整数。别处不需要 —— 一旦别处出现
 *       reinterpret_cast，tools/gates.py 的 C4 检查就会红（参见该脚本的 C4 段）。
 * @note 符号由链接脚本给出：__kernel_end 定义在 linker.ld 的栈之后。
 */

extern "C" char __kernel_end[];

extern "C" kernel::lib::u64 boot_root_pt[512];

namespace kernel::arch {

/**
 * @brief 内核映像起始的物理地址。
 *
 * @return 0x0000_0000_8020_0000（OpenSBI 把 S 态入口放在这里）。
 *
 * @note 直接返回常量而不是去取符号地址：这个值由链接脚本写死，而链接器符号给出的是
 *       虚拟地址 —— 取符号反而会把 VMA 与 PA 混起来（下面两个函数正是在处理这件事）。
 */
lib::u64 kernel_start_pa() noexcept
{
    /* KERNEL_LMA 是常量，不需要取符号地址 */
    return 0x0000'0000'8020'0000ull;
}

/**
 * @brief 内核映像结束的物理地址（链接脚本的 __kernel_end 之后）。
 *
 * @return 映像尾的物理地址（页对齐前的原值）。
 *
 * @warning 链接器给的是 VMA；减掉直映射基址才是 PA —— 漏这一步会静默毁掉整个帧池
 *          （vm::init 会以为内核一直占到 RAM 末尾，表现为 free=0 而无任何报错）。
 */
lib::u64 kernel_end_pa() noexcept
{
    /* 链接器给的是 VMA；减掉直映射基址才是 PA —— 漏这一步会静默毁掉整个帧池。 */
    return reinterpret_cast<lib::u64>(__kernel_end) - Direct_base;   // ADR-0015 豁免点
}

extern "C" lib::u8 __initramfs_start[];
extern "C" lib::u8 __initramfs_end[];

/**
 * @brief 内嵌 initramfs 的起始指针。
 *
 * @return 指向 CPIO newc 归档的第一个字节（内核地址空间的指针，不是物理地址）。
 * @note 归档在链接期被并进内核映像；内核只把它当只读数据。
 */
const lib::u8* initramfs_begin() noexcept { return __initramfs_start; }

/**
 * @brief 内嵌 initramfs 的字节数。
 *
 * @return __initramfs_end 与 __initramfs_start 之差（由链接脚本给的两个符号算出）。
 */
lib::usize initramfs_size() noexcept
{
    return static_cast<lib::usize>(__initramfs_end - __initramfs_start);
}

/**
 * @brief 引导根页表的物理地址。
 *
 * @return boot_root_pt 的物理地址（当前 satp 指向的那张表）。
 *
 * @warning 同上：符号是 VMA，物理地址要减 Direct_base。
 */
lib::u64 boot_root_pa() noexcept
{
    /* 同上：符号是 VMA，物理地址要减 Direct_base。 */
    return reinterpret_cast<lib::u64>(boot_root_pt) - Direct_base;   // ADR-0015 豁免点
}

} // namespace kernel::arch
