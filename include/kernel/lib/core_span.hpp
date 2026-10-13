#ifndef KERNEL_LIB_CORE_SPAN_HPP
#define KERNEL_LIB_CORE_SPAN_HPP

/* lib：`Span<T>`（S4.7 F10）—— "指针 + 长度"的唯一表达方式。
 * 裸指针不得跨越模块接口（C4 / S3.3）。
 *
 * 头文件而非 src/：模板，见 ADR-0019。*/

#include <kernel/lib/types.hpp>

namespace kernel::lib {

template <class T>
class Span {
public:
    constexpr Span() noexcept = default;
    constexpr Span(T* data, usize size) noexcept : data_{ data }, size_{ size } {}

    /* 从内建数组推导长度（避免调用点手写 sizeof/sizeof） */
    template <usize N>
    constexpr Span(T (&arr)[N]) noexcept : data_{ arr }, size_{ N } {}

    [[nodiscard]] constexpr T*    data() const noexcept { return data_; }
    [[nodiscard]] constexpr usize size() const noexcept { return size_; }
    [[nodiscard]] constexpr bool  empty() const noexcept { return size_ == 0; }

    [[nodiscard]] constexpr T& operator[](usize i) const noexcept { return data_[i]; }

    [[nodiscard]] constexpr T* begin() const noexcept { return data_; }
    [[nodiscard]] constexpr T* end() const noexcept { return data_ + size_; }

    /* 前 n 个元素。n 超过 size 时截到 size（不 panic：这是可预期失败，
     * 且调用方拿到的仍是一个合法视图）。 */
    [[nodiscard]] constexpr Span<T> first(usize n) const noexcept
    {
        return Span<T>{ data_, n < size_ ? n : size_ };
    }

    /* 丢弃前 off 个元素。 */
    [[nodiscard]] constexpr Span<T> drop(usize off) const noexcept
    {
        return off < size_ ? Span<T>{ data_ + off, size_ - off } : Span<T>{};
    }

private:
    T*    data_ = nullptr;   // F14
    usize size_ = 0;         // F14
};

/* ---- F2 ---- */

constexpr int probe_arr[4]{ 10, 20, 30, 40 };

static_assert(Span<const int>{}.empty());
static_assert(Span<const int>{}.size() == 0);
static_assert(Span<const int>{ probe_arr }.size() == 4);
static_assert(Span<const int>{ probe_arr }[2] == 30);
static_assert(Span<const int>{ probe_arr }.first(2).size() == 2);
static_assert(Span<const int>{ probe_arr }.first(99).size() == 4);   // 截断而非越界
static_assert(Span<const int>{ probe_arr }.drop(1).size() == 3);
static_assert(Span<const int>{ probe_arr }.drop(1)[0] == 20);
static_assert(Span<const int>{ probe_arr }.drop(99).size() == 0);    // 越界 → 空视图
static_assert(Span<const int>{ probe_arr }.end() - Span<const int>{ probe_arr }.begin() == 4);

} // namespace kernel::lib

#endif
