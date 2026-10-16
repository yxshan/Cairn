#ifndef KERNEL_LIB_CORE_OPTIONAL_HPP
#define KERNEL_LIB_CORE_OPTIONAL_HPP

/**
 * @brief lib：`Optional<T>` —— "缺失"的唯一表达方式（参见 S4.7 F10）。
 *
 * @resp    表达"有值 / 无值"两种状态，并给出取值、取值或回退、以及对值做变换。
 * @nonresp 不表达"为什么没有"：需要把失败原因带出去时用 `Result<T,E>`；
 *          本类型只有"有"与"没有"，没有错误值，也不做任何策略判断。
 * @onfail  "没有"不是错误：`value()` 在无值时返回默认构造的 T（见 @warning），
 *          因此调用方必须先看 `has_value()` 再取。
 *
 * @warning `value()` 不做检查：无值时它返回默认构造的 T，既不 panic 也不是未定义行为
 *          —— 所以"忘了判"不会有任何提示，只能靠调用方自觉。
 * @note 与 `Result` 同样的布局取舍：T 常驻 + has_ 标志（不用 union）。
 *       理由见 core_result.hpp 的说明，一句话概括是：值类型要求可默认构造，
 *       于是双字段没有生命周期问题，代价只是 sizeof 变大。
 * @note 头文件而非 src/：模板不能放在 .cpp 里（参见 ADR-0019）。
 */

#include <kernel/lib/types.hpp>

namespace kernel::lib {

template <class T>
class Optional {
public:
    constexpr Optional() noexcept = default;
    constexpr Optional(T v) noexcept : value_{ v }, has_{ true } {}

    /// @brief 是否持有值。
    [[nodiscard]] constexpr bool has_value() const noexcept { return has_; }
    /// @brief 与 has_value 同义，供 `if (o)` 这种写法使用（explicit，不会隐式转成整数）。
    [[nodiscard]] constexpr explicit operator bool() const noexcept { return has_; }

    /* const 与非 const 两个版本都要有，与 `Result` 一样：缺了可写版本，调用方就拿不到
     * 能改的内部对象。
     * （M0-13 实测撞到：只有 const 版时，`Optional<Snapshot>::value().as` 取不出可改的空间，
     *   而 `free_user_pages` 要的就是 `Address_space&`。） */
    [[nodiscard]] constexpr const T& value() const noexcept { return value_; }
    [[nodiscard]] constexpr T&       value()       noexcept { return value_; }
    /// @brief 有值则返回它，否则返回 `fallback`。
    [[nodiscard]] constexpr T value_or(T fallback) const noexcept
    {
        return has_ ? value_ : fallback;
    }

    /// @brief 有值时对它应用 `f` 并把结果包回 Optional；无值时原样返回无值。
    /// @note 返回类型是 `Optional<decltype(f(value))>`，所以变换允许改类型。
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

/* ---- 纯粹性证明（参见 F2）---- */

/* 下面这些 constexpr 探针把"有值 / 无值 / 变换 / 可写引用"四条语义钉在编译期：
 * 编译不过就等于语义被改坏，不需要运行期测试。 */
constexpr Optional<int> somes() noexcept { return Optional<int>{ 5 }; }
constexpr Optional<int> nones() noexcept { return Optional<int>{}; }

static_assert( somes().has_value());
static_assert( somes().value() == 5);
static_assert(!nones().has_value());
static_assert( nones().value_or(9) == 9);
static_assert( somes().value_or(9) == 5);
static_assert( somes().transform([](int v) noexcept { return v + 1; }).value() == 6);
static_assert(!nones().transform([](int v) noexcept { return v + 1; }).has_value());

/** @brief 非 const 版本确实给出可写引用（M0-13 补上） */
constexpr int mutable_optional() noexcept
{
    Optional<int> o{ 1 };
    o.value() = 42;
    return o.value();
}
static_assert(mutable_optional() == 42);

} // namespace kernel::lib

#endif
