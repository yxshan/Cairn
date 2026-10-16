#ifndef KERNEL_SYSCALL_BOOT_SEQ_HPP
#define KERNEL_SYSCALL_BOOT_SEQ_HPP

/**
 * @brief 引导编排：内核入口与启动序列（参见 ADR-0018，其中决定不设 `boot` 模块，
 *        这份职责归 `syscall`）。
 *
 * @resp    提供内核的 C 入口 `kernel_main`，由它按顺序初始化各模块、建立 idle、
 *          装载 init 并跑起来。
 * @nonresp 不实现任何被编排模块的内部逻辑：这里只有"按什么顺序做什么"，
 *          各模块的职责见各自文件。
 * @onfail  初始化失败即停机（`panic`）：引导期没有"向上返回错误"的调用方。
 *
 * @note 为什么编排放在这里：`syscall` 在依赖矩阵里不依赖任何受限方向，
 *       是唯一能编排全部模块的位置（参见 S3.2）。
 */

namespace kernel::syscall {

/** @brief 由 `src/arch/riscv64/boot.S` 的 `_start` 调用。不返回。 */
extern "C" void kernel_main() noexcept;

} // namespace kernel::syscall

#endif
