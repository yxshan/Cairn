#ifndef KERNEL_LIB_CORE_RESULT_HPP
#define KERNEL_LIB_CORE_RESULT_HPP

/* lib：`Result<T,E>`（S4.7 F5）。
 *
 * 手写，不引入 `<expected>`（S4.8.5）；**命名对齐 `std::expected`**，以便将来无痛替换：
 * `has_value` / `value` / `error` / `value_or` / `transform` / `and_then` / `or_else`。
 *
 * 布局取舍（把这个决定写下来，免得后来者以为是疏忽）：
 *   值为 T、错误为 E **同时占位**，而不是 union。
 *   理由：F14 要求值类型带默认成员初始化器 ⇒ 所有值类型都可默认构造 ⇒
 *   双字段方案不会有生命周期问题，且省掉了手写 placement new 与析构。
 *   代价是 sizeof 变大。按本项目的判据（"覆盖当前全部已设计用法的最小实现"）这是可接受的。
 *
 * 头文件而非 src/：**模板不能放在 .cpp 里**——这一点 S4.7 F1 未覆盖，见 ADR-0019。*/

#include <kernel/lib/types.hpp>

namespace kernel::lib {

/* 标记错误的载体，与 `std::unexpected` 同名同形。 */
template <class E>
struct Unexpected {
    E error{};
};

template <class E>
[[nodiscard]] constexpr Unexpected<E> unexpected(E e) noexcept
{
    return Unexpected<E>{ e };
}

template <class T, class E>
class Result {
public:
    constexpr Result(T v) noexcept : value_{ v }, ok_{ true } {}
    constexpr Result(Unexpected<E> u) noexcept : error_{ u.error }, ok_{ false } {}

    [[nodiscard]] constexpr bool has_value() const noexcept { return ok_; }
    [[nodiscard]] constexpr explicit operator bool() const noexcept { return ok_; }

    /* 与 `std::expected` 一样，**const 与非 const 两个版本都要有**。
     * （M0-7 实测撞到：只有 const 版时，`Result<Address_space,…>` 取不出可写的空间对象，
     *   而 `vm::map` 的第一个参数正是 `Address_space&`。） */
    [[nodiscard]] constexpr const T& value() const noexcept { return value_; }
    [[nodiscard]] constexpr T&       value()       noexcept { return value_; }
    [[nodiscard]] constexpr const E& error() const noexcept { return error_; }
    [[nodiscard]] constexpr E&       error()       noexcept { return error_; }

    [[nodiscard]] constexpr T value_or(T fallback) const noexcept
    {
        return ok_ ? value_ : fallback;
    }

    /* 成功则变换值；失败原样传递错误。 */
    template <class F>
    [[nodiscard]] constexpr auto transform(F f) const noexcept
    {
        using U = decltype(f(value_));
        if (ok_) { return Result<U, E>{ f(value_) }; }
        return Result<U, E>{ unexpected(error_) };
    }

    /* 成功则链到下一个 Result；失败原样传递错误。 */
    template <class F>
    [[nodiscard]] constexpr auto and_then(F f) const noexcept
    {
        using R = decltype(f(value_));
        if (ok_) { return f(value_); }
        return R{ unexpected(error_) };
    }

    /* 失败则用错误值链到下一个 Result；成功原样传递值。 */
    template <class F>
    [[nodiscard]] constexpr auto or_else(F f) const noexcept
    {
        using R = decltype(f(error_));
        if (!ok_) { return f(error_); }
        return R{ value_ };
    }

private:
    T    value_{};        // F14
    E    error_{};        // F14
    bool ok_ = false;     // F14
};

/* 无值返回（只要成败与错误）的常用形态：用单位类型当 T。 */
struct Unit {};

/* ---- F2：纯粹性由 static_assert 证明 ---- */

constexpr Result<int, int> r_ok()  noexcept { return Result<int, int>{ 7 }; }
constexpr Result<int, int> r_err() noexcept { return Result<int, int>{ unexpected(42) }; }

static_assert( r_ok().has_value());
static_assert( r_ok().value() == 7);
static_assert(!r_err().has_value());
static_assert( r_err().error() == 42);
static_assert( r_err().value_or(-1) == -1);

/* 非 const 版本确实给出可写引用 —— 这是 M0-7 补上的（原实现只有 const 重载） */
constexpr int mutable_access() noexcept
{
    auto r = Result<int, int>{ 1 };
    r.value() = 42;                 // 必须在非 const 对象上编得过
    auto e = Result<int, int>{ unexpected(7) };
    e.error() = 9;
    return r.value() + e.error();    // 42 + 9
}
static_assert(mutable_access() == 51);
static_assert( r_ok().value_or(-1) == 7);

// transform：只作用于成功分支
static_assert( r_ok().transform([](int v) noexcept { return v * 2; }).value() == 14);
static_assert(!r_err().transform([](int v) noexcept { return v * 2; }).has_value());

// and_then：成功分支改变错误类型也不影响失败分支的原样传递
static_assert( r_ok().and_then([](int v) noexcept {
                   return Result<long, int>{ static_cast<long>(v) + 1 }; }).value() == 8);
static_assert( r_err().and_then([](int v) noexcept {
                   return Result<long, int>{ static_cast<long>(v) }; }).error() == 42);

// or_else：只作用于失败分支
static_assert( r_err().or_else([](int e) noexcept {
                   return Result<int, long>{ static_cast<int>(e) + 1 }; }).value() == 43);
static_assert( r_ok().or_else([](int) noexcept {
                   return Result<int, long>{ -1 }; }).value() == 7);

} // namespace kernel::lib

#endif
