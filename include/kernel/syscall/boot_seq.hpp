#ifndef KERNEL_SYSCALL_BOOT_SEQ_HPP
#define KERNEL_SYSCALL_BOOT_SEQ_HPP

/* 引导编排（ADR-0018：**不设 `boot` 模块**；本职责归 `syscall`）。
 *
 * `syscall` 在 S3.2 的依赖矩阵里全 ✓，是唯一能编排全部模块的位置。*/

namespace kernel::syscall {

/* 由 `src/arch/riscv64/boot.S` 的 `_start` 调用。不返回。 */
extern "C" void kernel_main() noexcept;

} // namespace kernel::syscall

#endif
