#ifndef KERNEL_ARCH_CSR_HPP
#define KERNEL_ARCH_CSR_HPP

/**
 * @brief arch：CSR 与页表硬件操作。
 *
 * @resp    提供 CSR 的读写原语（satp / sstatus / scause / sscratch / stval / stvec /
 *          stimecmp）、当前 PC 的读取、TLB 刷新，以及 Sv39 的 satp 值构造。
 * @nonresp 不决定"何时"刷新或切换页表：刷新时机由 `vm` 决定，`arch` 只执行
 *          （参见 ADR-0015 §1.6）。也不做地址合法性与权限检查 —— 那是 `vm` 的事。
 * @onfail  全部是内联的单条指令，没有失败返回：CSR 不存在时硬件抛非法指令异常，
 *          由 trap 层兜底；读到什么就是什么，不做校验。
 *
 * @irq    所有函数都只是单条内联指令，可在中断上下文调用，不睡眠、不加锁。
 * @note   页表项本身的内存访问（pte_load / pte_store）不在本文件，而在 `arch/mem.hpp`；
 *         本文件只管 CSR 与 TLB 这两类"硬件指令"。
 */

#include <kernel/lib/types.hpp>

namespace kernel::arch {

/**
 * @brief 读 satp（页表根物理地址 + ASID）。
 * @return 当前 satp 的原始值。
 */
[[nodiscard]] inline lib::u64 read_satp() noexcept
{
    // 每次都真读 CSR（volatile）：satp 会被 write_satp 改变，缓存起来就会读到陈旧值。
    lib::u64 v; asm volatile("csrr %0, satp" : "=r"(v)); return v;
}

/**
 * @brief 写 satp，切换当前页表根。
 * @param[in] v 完整的 satp 值（用 `make_satp` 构造）。
 * @warning 写入即生效：新页表必须已经包含当前执行流（代码、栈、以及本函数返回路径）
 *          的映射，否则写入后的下一次取指就会缺页。
 */
inline void write_satp(lib::u64 v) noexcept { asm volatile("csrw satp, %0" ::"r"(v) : "memory"); }

/**
 * @brief 读 sstatus。
 * @return 当前 sstatus；调用方关心的是 SIE（全局中断允许）与 SPP（陷入前的特权级）。
 */
[[nodiscard]] inline lib::u64 read_sstatus() noexcept
{
    lib::u64 v; asm volatile("csrr %0, sstatus" : "=r"(v)); return v;
}

/**
 * @brief 读 scause（本次 trap 的原因码）。
 * @note 它由硬件在进入 trap 时写入，因此必须在处理本次 trap 期间读；
 *       晚读会被后来的 trap 覆盖。
 */
[[nodiscard]] inline lib::u64 read_scause() noexcept
{
    lib::u64 v; asm volatile("csrr %0, scause" : "=r"(v)); return v;
}

/**
 * @brief 读 sscratch（内核侧用来交换/暂存栈指针的那个槽位）。
 */
[[nodiscard]] inline lib::u64 read_sscratch() noexcept
{
    lib::u64 v; asm volatile("csrr %0, sscratch" : "=r"(v)); return v;
}

/**
 * @brief 读 stval（异常的附带值：缺页地址、非法指令编码等）。
 */
[[nodiscard]] inline lib::u64 read_stval() noexcept
{
    lib::u64 v; asm volatile("csrr %0, stval" : "=r"(v)); return v;
}

/**
 * @brief 读 sepc（本次陷入的返回地址）。
 * @return 当前 sepc 的原始值。
 * @note 它的含义取决于上下文：刚进 trap 时是"出错或被中断的那条指令的地址"；
 *       在普通代码里读到的是上一次 trap 留下的陈旧值。崩溃记录里这个字段
 *       因此只对"崩溃发生在 trap 处理期间"这一情形有精确定义 ——
 *       这一点在报告里如实写明，不假装它总是崩溃点。
 */
[[nodiscard]] inline lib::u64 read_sepc() noexcept
{
    lib::u64 v; asm volatile("csrr %0, sepc" : "=r"(v)); return v;
}

/**
 * @brief 读 stvec（trap 入口基址；本项目的无栈向量由 boot.S 设置）。
 */
[[nodiscard]] inline lib::u64 read_stvec() noexcept
{
    lib::u64 v; asm volatile("csrr %0, stvec" : "=r"(v)); return v;
}

/**
 * @brief 读当前 PC。
 * @return 本函数的返回地址附近的 PC 值。
 * @note 用途是验证 higher-half 真的生效（PC 落在内核虚拟地址窗口内）。
 */
[[nodiscard]] inline lib::u64 current_pc() noexcept
{
    // auipc x, 0 把当前 PC 装进寄存器：这是 RISC-V 上唯一"读 PC"的常规手段。
    lib::u64 pc; asm volatile("auipc %0, 0" : "=r"(pc)); return pc;
}

/**
 * @brief 全量刷新 TLB（所有地址空间的全部表项）。
 * @note 为什么可以直接全量刷：规范明确允许过度刷新，因此这是合法且正确的降级实现 ——
 *       调用点无须算出"到底哪些 VA 受影响"，正确性不受影响，代价只是一次多余的遍历。
 */
inline void sfence_vma_all() noexcept { asm volatile("sfence.vma" ::: "memory"); }

/**
 * @brief 按虚拟地址刷新 TLB。
 * @param[in] va 要刷新的虚拟地址。
 * @warning 在这种形式下 rs1 非零，硬件只作用于该地址对应的叶页表项：
 *          如果改动的是非叶项（下级页表指针），本函数刷不掉相关缓存，必须改用
 *          `sfence_vma_all`。
 */
inline void sfence_vma_addr(lib::u64 va) noexcept
{
    asm volatile("sfence.vma %0, x0" ::"r"(va) : "memory");
}

//  `stimecmp`（Sstc 扩展的定时器比较寄存器）。
// 用数值而不是助记符 —— 本机 GNU as 未必认得 `stimecmp` 这个名字。
inline constexpr lib::u64 Csr_stimecmp = 0x14D;

/**
 * @brief 读 stimecmp（Sstc 的定时器比较寄存器）。
 */
[[nodiscard]] inline lib::u64 read_stimecmp() noexcept
{
    // 同样写数值编码而非助记符，理由见上面 Csr_stimecmp 处：汇编器未必认得名字。
    lib::u64 v; asm volatile("csrr %0, 0x14D" : "=r"(v)); return v;
}

/**
 * @brief 写 stimecmp：下一次时钟中断的触发时刻（`time` 的绝对值）。
 */
inline void write_stimecmp(lib::u64 v) noexcept
{
    asm volatile("csrw 0x14D, %0" ::"r"(v) : "memory");
}

/**
 * @brief 构造 Sv39 的 satp 值：mode=8（Sv39），ASID=0。
 * @param[in] root_pa 页表根帧的物理地址。
 * @return 可直接写入 satp 的值。
 * @note 只取物理地址的低 44 位（satp 的 PPN 域只有这么宽）：
 *       多出来的高位在这里被静默丢掉，而不是让硬件去报错。
 */
[[nodiscard]] constexpr lib::u64 make_satp(lib::u64 root_pa) noexcept
{
    return (8ull << 60) | ((root_pa >> 12) & 0x0FFF'FFFF'FFFFull);
}

/* Sv39 的 satp.MODE 字段取值。 */
inline constexpr lib::u64 Sv39_mode = 8;

} // namespace kernel::arch

#endif
