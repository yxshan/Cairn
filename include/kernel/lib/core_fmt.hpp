#ifndef KERNEL_LIB_CORE_FMT_HPP
#define KERNEL_LIB_CORE_FMT_HPP

/**
 * @brief lib：格式化的纯核心（参见 S4.7 F1 与 F2）。
 *
 * @resp    把整数渲染成十进制 / 十六进制文本，并报告写了多少字符、是否被截断。
 * @nonresp 不做输出（那是 `console` 外壳的事）、不解释格式串（`%d` 之类由上层处理），
 *          也不分配内存。
 * @onfail  缓冲不足不算失败：截断并置 `truncated`，把"写不下了"如实报给调用方。
 *
 * @note 为什么这里没有 `constexpr`：`constexpr` 蕴含 `inline`，声明成 `constexpr`
 *       就必须在头文件里给出定义，而纯核心的条款要求纯代码落在
 *       `src/<模块>/core_*.cpp`。两者对非模板函数不可兼得。
 * @note 采用的解法（本文件对应 `src/lib/core_fmt.cpp`）：公开 API 是普通函数；
 *       `constexpr` 的实现留在 core_*.cpp 内部，
 *       由那里的 static_assert 断言该实现。于是"代码在 src/"与"有常量表达式求值"
 *       同时成立，代价是公开 API 本身不能用于常量表达式。
 * @note 模板是这个张力的例外 —— 它们只能定义在头文件里，参见 ADR-0019。
 */

#include <kernel/lib/core_span.hpp>
#include <kernel/lib/types.hpp>

namespace kernel::lib {

/**
 * @brief 一次格式化的结果。
 * @invariant `truncated` 为真时 `written` 等于目标缓冲的长度：写进去的正好是能装下的
 *            那部分。
 * @note 两个字段都带默认成员初始化器（要求见 F14，参见之）。
 */
struct Fmt_result {
    usize written   = 0;      // F14
    bool  truncated = false;  // F14
};

/**
 * @brief 无符号十进制渲染。
 * @param[out] out 目标缓冲。
 * @param[in]  v   要渲染的值。
 * @return 写入的字符数与截断标志。
 * @post 缓冲不足时截断并保留高位（丢掉的是低位数字），`truncated` 置真。
 */
[[nodiscard]] Fmt_result to_dec(Span<char> out, u64 v) noexcept;

/**
 * @brief 无符号十六进制渲染（小写、不带 `0x` 前缀）。
 * @param[out] out 目标缓冲。
 * @param[in]  v   要渲染的值。
 * @return 写入的字符数与截断标志。
 */
[[nodiscard]] Fmt_result to_hex(Span<char> out, u64 v) noexcept;

/**
 * @brief 有符号十进制渲染（负值时自带 `-`）。
 * @param[out] out 目标缓冲。
 * @param[in]  v   要渲染的值。
 * @return 写入的字符数与截断标志。
 * @note 负数走无符号取负：直接对 i64 取反会在最小值（-2^63）上溢出。
 * @note 缓冲长度为 0 时连符号都放不下，此时直接报截断，不去写 out[0]。
 */
[[nodiscard]] Fmt_result to_i64_dec(Span<char> out, i64 v) noexcept;

} // namespace kernel::lib

#endif
