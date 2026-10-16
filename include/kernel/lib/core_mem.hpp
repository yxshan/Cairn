#ifndef KERNEL_LIB_CORE_MEM_HPP
#define KERNEL_LIB_CORE_MEM_HPP

/**
 * @brief lib：内存原语（参见 S4.1 的"必须自行提供"）。
 *
 * @resp    提供 `fill` / `copy` / `move` / `compare` 四个按 `Span` 表达的原语，
 *          以及编译器生成的调用所需的 `memset` / `memcpy` / `memmove` / `memcmp` 垫片。
 * @nonresp 不分配内存、不检查长度、不认识任何对象语义。
 * @onfail  没有失败返回：长度由 `Span` 自带，越界说明调用方算错了长度 ——
 *          本模块既不检查也不报告。
 *
 * @note 分工：纯核心（本头文件加 `src/lib/core_mem.cpp`）按 `Span` 表达、
 *       可由 `constexpr` 求值、并由 static_assert 证明（参见 F2）；
 *       C ABI 垫片是另一件事 —— 编译器生成的调用用的是 C 名字
 *       （零初始化一个大对象就会生成 `memset`）。
 * @note 垫片是纯转发，不用 `reinterpret_cast`：从 `void*` 到 `u8*` 是 `static_cast`，
 *       ADR-0015 的禁令不适用于它（参见之）。
 * @note 头文件而非 src/：本身是非模板，本可以让调用方只看声明；
 *       但 `Span` 参数需要完整类型，所以仍放在 `include/`。
 */

#include <kernel/lib/core_span.hpp>
#include <kernel/lib/types.hpp>

namespace kernel::lib {

/**
 * @brief 把 `dst` 的每个字节写成 `value`。
 * @param[out] dst   目标视图。
 * @param[in]  value 每个字节要写的值。
 */
void fill(Span<u8> dst, u8 value) noexcept;

/**
 * @brief 按字节复制。
 * @param[out] dst 目标视图。
 * @param[in]  src 源视图。
 * @pre  两个视图不重叠，或重叠且 dst 在 src 之前。
 * @warning 反向重叠（dst 落在 src 中间及其后）时必须改用 `move`：
 *          本函数不保证那种情形的结果。
 */
void copy(Span<u8> dst, Span<const u8> src) noexcept;

/**
 * @brief 处理重叠的复制，等价于 memmove 的语义。
 * @param[out] dst 目标视图。
 * @param[in]  src 源视图。
 * @note 为什么它必须存在：`copy` 省掉了方向判断，重叠时结果不确定；
 *       两个函数并存，让调用点显式选一次。
 */
void move(Span<u8> dst, Span<const u8> src) noexcept;

/**
 * @brief 字典序比较。
 * @param[in] a 左操作数。
 * @param[in] b 右操作数。
 * @return `a < b` 返回负数，相等返回 0，`a > b` 返回正数。
 * @note 只比较到两个视图较短的那个长度：前缀相等时按长度判定。
 */
[[nodiscard]] i32 compare(Span<const u8> a, Span<const u8> b) noexcept;

} // namespace kernel::lib

/**
 * @brief 编译器生成的调用所用的 C 名字。
 *
 * @note 这几个垫片必须存在，否则链接期会缺 `memset` 之类的符号：
 *       编译器会为"零初始化一个大对象""结构体赋值"自动生成对它们的调用，
 *       而 freestanding 环境不提供标准库实现。
 */
extern "C" {
void* memset(void* dst, int c, unsigned long n) noexcept;
void* memcpy(void* dst, const void* src, unsigned long n) noexcept;
void* memmove(void* dst, const void* src, unsigned long n) noexcept;
int   memcmp(const void* a, const void* b, unsigned long n) noexcept;
}

#endif
