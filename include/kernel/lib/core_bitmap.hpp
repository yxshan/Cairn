#ifndef KERNEL_LIB_CORE_BITMAP_HPP
#define KERNEL_LIB_CORE_BITMAP_HPP

/* lib：`Bitmap<N>`（S3.1 列在 lib 下；`vm` 的页帧分配器用它）。
 *
 * 关于 F3 的一点说明（**解释，不是改条款**）：
 *   F3 说"值类型（**数据聚合**）不提供 setter"。位图是**可变容器**，不是数据聚合——
 *   同一行的 `IntrusiveList` 同理。所以本类型有修改器。
 *   修改器的命名服从 **F12**："修改状态者用祈使式动词"（`set` / `clear` / `take_*`）。
 *
 * 越界位的处理（这是本类型唯一容易写错的地方）：
 *   `N` 不是 64 的整数倍时，最后一个字的**高位属于别的东西**。
 *   本实现把它们**视为已占用**，于是 `take_*` 永远不会分配出去（而不是悄悄返回一个
 *   超出 `N` 的索引）。实测断言覆盖了 `N = 100` 这个非整倍数情形。
 *
 * 头文件而非 src/：模板，见 ADR-0019。*/

#include <kernel/lib/core_optional.hpp>
#include <kernel/lib/types.hpp>

namespace kernel::lib {

template <usize N>
class Bitmap {
public:
    static constexpr usize size() noexcept { return N; }

    [[nodiscard]] constexpr bool test(usize i) const noexcept
    {
        return i >= N ? true : bit_is_set(i);          // 越界视为已占用
    }

    /* 置 1。i >= N 时静默忽略（不是可预期失败，而是编程错误，故由调用方 KASSERT）。 */
    constexpr void set(usize i) noexcept
    {
        if (i < N) { words_[i / 64] |= (1ull << (i % 64)); }
    }

    constexpr void clear(usize i) noexcept
    {
        if (i < N) { words_[i / 64] &= ~(1ull << (i % 64)); }
    }

    constexpr void clear_all() noexcept
    {
        for (usize w = 0; w < Words; ++w) { words_[w] = 0; }
    }

    /* 值为 0 的位数（**只数 i < N 的位**）。 */
    [[nodiscard]] constexpr usize count_clear() const noexcept
    {
        usize n = 0;
        for (usize i = 0; i < N; ++i) {
            if (!bit_is_set(i)) { ++n; }
        }
        return n;
    }

    [[nodiscard]] constexpr bool empty() const noexcept { return count_clear() == N; }
    [[nodiscard]] constexpr bool full() const noexcept { return count_clear() == 0; }

    /* 取第一个 0 位，置 1 并返回其索引。全满时返回空。 */
    [[nodiscard]] constexpr Optional<usize> take_first_clear() noexcept
    {
        for (usize w = 0; w < Words; ++w) {
            u64 free_bits = ~words_[w];
            if (w == Words - 1) { free_bits &= valid_mask_of_last_word(); }
            if (free_bits != 0) {
                const usize bit = static_cast<usize>(__builtin_ctzll(free_bits));
                words_[w] |= (1ull << bit);
                return Optional<usize>{ w * 64 + bit };
            }
        }
        return Optional<usize>{};
    }

    /* 取**连续 n 个** 0 位，全部置 1，返回起始索引。找不到返回空。
     * （`01-vm` 把它列为"现在就该留"的扩展点：将来要连续帧时不必改接口。） */
    [[nodiscard]] constexpr Optional<usize> take_run(usize n) noexcept
    {
        if (n == 0 || n > N) { return Optional<usize>{}; }

        usize run = 0;
        usize start = 0;
        for (usize i = 0; i < N; ++i) {
            if (bit_is_set(i)) { run = 0; continue; }
            if (run == 0) { start = i; }
            ++run;
            if (run == n) {
                for (usize j = start; j < start + n; ++j) { words_[j / 64] |= (1ull << (j % 64)); }
                return Optional<usize>{ start };
            }
        }
        return Optional<usize>{};
    }

private:
    static constexpr usize Words = (N + 63) / 64;

    [[nodiscard]] constexpr bool bit_is_set(usize i) const noexcept
    {
        return (words_[i / 64] & (1ull << (i % 64))) != 0;
    }

    /* 最后一个字里属于本 bitmap 的位数对应的掩码；越界位为 0（于是 ~ 之后成为"已占用"）。 */
    [[nodiscard]] static constexpr u64 valid_mask_of_last_word() noexcept
    {
        constexpr usize rem = N % 64;
        return rem == 0 ? ~0ull : ((1ull << rem) - 1);
    }

    u64 words_[Words]{};   // F14
};

/* ================= F2：纯粹性由 static_assert 证明 ================= */

constexpr bool bitmap_basics() noexcept
{
    Bitmap<128> b{};
    if (!b.empty() || b.full()) { return false; }
    if (b.count_clear() != 128) { return false; }

    const auto a = b.take_first_clear();
    if (!a.has_value() || a.value() != 0) { return false; }
    const auto c = b.take_first_clear();
    if (!c.has_value() || c.value() != 1) { return false; }
    if (b.count_clear() != 126) { return false; }
    if (!b.test(0) || !b.test(1) || b.test(2)) { return false; }

    b.clear(0);
    if (b.test(0) || b.count_clear() != 127) { return false; }
    const auto d = b.take_first_clear();
    return d.has_value() && d.value() == 0;
}
static_assert(bitmap_basics());

/* N 不是 64 的整数倍：越界位**绝不能被分配出去** */
constexpr bool bitmap_partial_word() noexcept
{
    Bitmap<100> b{};
    if (b.count_clear() != 100) { return false; }

    usize taken = 0;
    while (b.take_first_clear().has_value()) { ++taken; }
    if (taken != 100) { return false; }        // 恰好 100 个，不多不少
    if (!b.full()) { return false; }
    if (b.take_first_clear().has_value()) { return false; }

    /* 越界索引必须报告"已占用" */
    return b.test(100) && b.test(127) && b.test(999);
}
static_assert(bitmap_partial_word());

/* 非整倍数的边界：N = 1 / 64 / 65 */
constexpr bool bitmap_edges() noexcept
{
    Bitmap<1> one{};
    if (one.count_clear() != 1) { return false; }
    const auto t = one.take_first_clear();
    if (!t.has_value() || t.value() != 0) { return false; }
    if (!one.full() || one.take_first_clear().has_value()) { return false; }

    Bitmap<64> w64{};
    for (usize i = 0; i < 64; ++i) { if (!w64.take_first_clear().has_value()) { return false; } }
    if (!w64.full()) { return false; }

    Bitmap<65> w65{};
    for (usize i = 0; i < 65; ++i) { if (!w65.take_first_clear().has_value()) { return false; } }
    return w65.full() && !w65.take_first_clear().has_value();
}
static_assert(bitmap_edges());

/* 连续段：跨字边界也必须找得到 */
constexpr bool bitmap_runs() noexcept
{
    Bitmap<128> b{};
    b.set(0);
    b.set(1);
    const auto r = b.take_run(3);
    if (!r.has_value() || r.value() != 2) { return false; }
    if (!b.test(2) || !b.test(3) || !b.test(4) || b.test(5)) { return false; }

    /* 跨字边界：先把 60..67 清出来，再取 8 连 */
    Bitmap<128> c{};
    for (usize i = 0; i < 128; ++i) { if (i < 60 || i > 67) { c.set(i); } }
    const auto r2 = c.take_run(8);
    if (!r2.has_value() || r2.value() != 60) { return false; }
    if (c.take_run(1).has_value()) { return false; }   // 已满

    /* 请求长度超过容量 */
    Bitmap<8> sm{};
    return !sm.take_run(9).has_value() && !sm.take_run(0).has_value();
}
static_assert(bitmap_runs());

/* 规模：32768 = 128 MiB / 4 KiB，是 `01-vm` 当时的用量；
 * 现在机器是 512 MiB，真实池子在 `phys.cpp` 里跟着 `RAM_SIZE` 走。
 * 这里保留 32768 作为**算法证明的规模**（证明的是 `take_run` 的语义，与池子多大无关）。
 * 一次 take_run(32768) 必须能取到整个池。 */
constexpr bool bitmap_realistic_scale() noexcept
{
    Bitmap<32768> frames{};
    if (frames.count_clear() != 32768) { return false; }
    const auto all = frames.take_run(32768);
    return all.has_value() && all.value() == 0 && frames.full();
}
static_assert(bitmap_realistic_scale());

} // namespace kernel::lib

#endif
