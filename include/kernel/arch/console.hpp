#ifndef KERNEL_ARCH_CONSOLE_HPP
#define KERNEL_ARCH_CONSOLE_HPP

/* 控制台接口（arch 模块）。
 *
 * ADR-0017 §3：**早期控制台走 SBI** —— arch 因此不必知道 UART 的地址。
 * dev 就绪后，`console_putc` 转发给 dev，**不保留第二条写入路径**。
 *
 * 与 `lib` 的关系：`arch` 是 **sink 的提供方**，`lib` 是 sink 的持有方。
 * 方向 `arch → lib`（S3.2 允许）。*/

namespace kernel::arch {

/* 逐字符输出（当前实现：SBI legacy console putchar）。 */
void console_putc(char c) noexcept;

/* 以 NUL 结尾的字符串。 */
void console_write(const char* s) noexcept;

/* 十六进制（带 0x 前缀）。实现复用 `lib::to_hex`。 */
void console_write_hex(unsigned long v) noexcept;

/* 停机：不返回。作为 `lib` 的 halt sink 被安装。 */
[[noreturn]] void halt() noexcept;

/* 由 boot.S 的无栈 trap 向量调用 —— **不依赖栈、也不依赖 lib 的 sink**，
 * 因为它们可能在任何初始化之前被调用。 */
extern "C" void arch_early_putstr(const char* s) noexcept;
extern "C" void arch_early_puthex(unsigned long v) noexcept;

} // namespace kernel::arch

#endif
