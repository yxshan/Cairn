#include <kernel/arch/layout.hpp>

/* ⚠️ ADR-0015 §1.5 登记的**唯一 `reinterpret_cast` 豁免点**。
 *
 * 理由：只有这里需要把"链接器给的符号地址"变成整数。别处不需要 ——
 * 一旦别处出现 `reinterpret_cast`，`tools/gates.py` 的 C4 检查就会红。
 *
 * 符号由链接脚本给出：`__kernel_end` 定义在 `linker.ld` 的栈之后。 */

extern "C" char __kernel_end[];

extern "C" kernel::lib::u64 boot_root_pt[512];

namespace kernel::arch {

lib::u64 kernel_start_pa() noexcept
{
    /* KERNEL_LMA 是常量，不需要取符号地址 */
    return 0x0000'0000'8020'0000ull;
}

lib::u64 kernel_end_pa() noexcept
{
    /* 链接器给的是 VMA；减掉直映射基址才是 PA —— 漏这一步会静默毁掉整个帧池。 */
    return reinterpret_cast<lib::u64>(__kernel_end) - Direct_base;   // ADR-0015 豁免点
}

extern "C" lib::u8 __initramfs_start[];
extern "C" lib::u8 __initramfs_end[];

const lib::u8* initramfs_begin() noexcept { return __initramfs_start; }

lib::usize initramfs_size() noexcept
{
    return static_cast<lib::usize>(__initramfs_end - __initramfs_start);
}

lib::u64 boot_root_pa() noexcept
{
    /* 同上：符号是 VMA，物理地址要减 Direct_base。 */
    return reinterpret_cast<lib::u64>(boot_root_pt) - Direct_base;   // ADR-0015 豁免点
}

} // namespace kernel::arch
