#ifndef KERNEL_ARCH_CONSOLE_HPP
#define KERNEL_ARCH_CONSOLE_HPP

/**
 * @brief 控制台接口（arch 模块）：单字符、字符串、十六进制的输出，以及停机。
 *
 * @resp    把字节送到早期控制台。当前实现走 SBI 的 legacy console putchar，
 *          因此 arch 不必知道 UART 的地址（参见 ADR-0017 §3）。
 *          dev 就绪后，`console_putc` 转发给 dev，不保留第二条写入路径。
 *          另提供完全不依赖初始化状态的早期输出（`arch_early_*`），
 *          供 boot.S 的无栈 trap 向量使用。
 * @nonresp 不负责格式化（那是 `lib` 的 `core_fmt`）、不负责缓冲、不负责并发串行化，
 *          也不决定"什么时候该输出什么"。
 * @onfail  本模块没有失败返回：写不出去就丢字符，调用方拿不到错误。
 *          需要可靠性的调用方自己加确认机制，本模块不假装有。
 *
 * @note 与 `lib` 的关系：arch 是 sink 的提供方，lib 是 sink 的持有方；
 *       依赖方向是 arch 指向 lib（参见 S3.2）。
 */

namespace kernel::arch {

/**
 * @brief 逐字符输出。
 * @param[in] c 要输出的字符。
 * @pre sink 已安装；未安装时输出静默丢弃（原因见 `lib/console.hpp` 的边界说明）。
 */
void console_putc(char c) noexcept;

/**
 * @brief 输出以 NUL 结尾的字符串。
 * @param[in] s 字符串首地址。
 * @warning 必须是 NUL 结尾的可读内存；传空指针是未定义行为，本函数不做检查。
 */
void console_write(const char* s) noexcept;

/**
 * @brief 输出十六进制，带 `0x` 前缀。
 * @param[in] v 要打印的值。
 * @note 实现复用 `lib::to_hex`，因此 sink 未安装时本函数同样静默。
 */
void console_write_hex(unsigned long v) noexcept;

/**
 * @brief 停机，不返回。
 * @note 作为 `lib` 的 halt sink 被安装：`lib` 只持有函数指针，不认识具体停机方式。
 */
[[noreturn]] void halt() noexcept;

/**
 * @brief 引导与崩溃路径专用的早期输出（字符串 / 十六进制）。
 *
 * @note 为什么必须另开一对函数：它们可能在任何初始化之前被调用，
 *       所以既不依赖栈，也不依赖 `lib` 的 sink。常规代码请用 `console_write`。
 */
extern "C" void arch_early_putstr(const char* s) noexcept;
extern "C" void arch_early_puthex(unsigned long v) noexcept;

} // namespace kernel::arch

#endif
