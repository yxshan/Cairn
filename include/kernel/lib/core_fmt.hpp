#ifndef KERNEL_LIB_CORE_FMT_HPP
#define KERNEL_LIB_CORE_FMT_HPP

/* lib：格式化的**纯核心**（S4.7 F1/F2）。
 * 定义在 `src/lib/core_fmt.cpp`，每一条都由 `static_assert` 证明（F2）。
 *
 * ⚠️ 为什么这里**没有** `constexpr`：
 *   `constexpr` 蕴含 `inline`，声明为 `constexpr` 就必须在头文件里给出定义，
 *   而 F1 要求纯代码落在 `src/<模块>/core_*.cpp`。两者对**非模板**函数不可兼得。
 *
 *   采用的解法：**公开 API 是普通函数；`constexpr` 的实现留在 core_*.cpp 内部，
 *   `static_assert` 断言该实现**。于是 F1（代码在 src/）与 F2（有常量表达式求值）
 *   同时成立，代价是公开 API 本身不能用于常量表达式。
 *
 *   模板是这个张力的例外——它们**只能**定义在头文件里，见 ADR-0019。*/

#include <kernel/lib/core_span.hpp>
#include <kernel/lib/types.hpp>

namespace kernel::lib {

struct Fmt_result {
    usize written   = 0;      // F14
    bool  truncated = false;  // F14
};

/* 无符号十进制 → out。缓冲不足时截断（保留高位）。 */
[[nodiscard]] Fmt_result to_dec(Span<char> out, u64 v) noexcept;

/* 无符号十六进制（小写，无前缀）→ out。 */
[[nodiscard]] Fmt_result to_hex(Span<char> out, u64 v) noexcept;

/* 有符号十进制 → out（自带 '-'）。 */
[[nodiscard]] Fmt_result to_i64_dec(Span<char> out, i64 v) noexcept;

} // namespace kernel::lib

#endif
