#ifndef KERNEL_LIB_CORE_OPTIONAL_HPP
#define KERNEL_LIB_CORE_OPTIONAL_HPP

/* lib：`Optional<T>`（S4.7 F10）—— "缺失"的唯一表达方式。
 *
 * 与 `Result` 同样的布局取舍：T 常驻 + has_ 标志（不 union）。
 * 见 core_result.hpp 的说明。
 *
 * 头文件而非 src/：模板，见 ADR-0019。*/

#include <kernel/lib/types.hpp>

namespace kernel::lib {

template <class T>
class Optional {
public:
    constexpr Optional() noexcept = default;
    constexpr Optional(T v) noexcept : value_{ v }, has_{ true } {}

    [[nodiscard]] constexpr bool has_value() const noexcept { return has_; }
    [[nodiscard]] constexpr explicit operator bool() const noexcept { return has_; }

    /* const 与非 const **两个版本都要有**，与 `Result` 一样。
     * （M0-13 实测撞到：只有 const 版时，`Optional<Snapshot>::value().as` 取不出可改的空间，
     *   而 `free_user_pages` 要的就是 `Address_space&`。） */
    [[nodiscard]] constexpr const T& value() const noexcept { return value_; }
    [[nodiscard]] constexpr T&       value()       noexcept { return value_; }
    [[nodiscard]] constexpr T value_or(T fallback) const noexcept
    {
        return has_ ? value_ : fallback;
    }

    template <class F>
    [[nodiscard]] constexpr auto transform(F f) const noexcept
    {
        using U = decltype(f(value_));
        if (has_) { return Optional<U>{ f(value_) }; }
        return Optional<U>{};
    }

private:
    T    value_{};        // F14
    bool has_ = false;    // F14
};

/* ---- F2 ---- */

constexpr Optional<int> somes() noexcept { return Optional<int>{ 5 }; }
constexpr Optional<int> nones() noexcept { return Optional<int>{}; }

static_assert( somes().has_value());
static_assert( somes().value() == 5);
static_assert(!nones().has_value());
static_assert( nones().value_or(9) == 9);
static_assert( somes().value_or(9) == 5);
static_assert( somes().transform([](int v) noexcept { return v + 1; }).value() == 6);
static_assert(!nones().transform([](int v) noexcept { return v + 1; }).has_value());

/* 非 const 版本确实给出可写引用（M0-13 补上） */
constexpr int mutable_optional() noexcept
{
    Optional<int> o{ 1 };
    o.value() = 42;
    return o.value();
}
static_assert(mutable_optional() == 42);

} // namespace kernel::lib

#endif
