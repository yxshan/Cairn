#ifndef KERNEL_LIB_CORE_BITMAP_HPP
#define KERNEL_LIB_CORE_BITMAP_HPP

/**
 * @brief lib：`Bitmap<N>` —— 固定大小的位图（`vm` 的页帧分配器就用它）。
 *
 * @resp    按位记录占用情况，并提供"取第一个空闲位""取连续 n 个空闲位"以及
 *          空闲计数这些分配器需要的操作。
 * @nonresp 不分配内存、不认识"页帧"是什么（把位图当帧池用是 `vm` 的事），
 *          也不做并发保护：同时取用必须由调用方自己串行化。
 * @onfail  没有空位不算失败：`take_first_clear` 与 `take_run` 返回空 Optional，
 *          要不要因此报 ENOMEM 由调用方决定。
 *
 * @invariant 越界索引（`i >= N`）一律报告"已占用"：`test` 对它返回 true，
 *            `take_*` 永远不会把它分配出去。
 * @note 关于"值类型不提供 setter"的例外（这是解释，不是改条款）：那条规矩针对的是
 *       数据聚合；位图是可变的容器，与同一行的 `IntrusiveList` 同理，所以本类型有
 *       修改器。修改器的命名服从"修改状态者用祈使式动词"：`set` / `clear` / `take_*`
 *       （参见 F3 与 F12）。
 * @note 越界位的处理是本类型唯一容易写错的地方：`N` 不是 64 的整数倍时，
 *       最后一个字的高位属于别的东西。本实现把它们视为已占用 —— 而不是悄悄返回一个
 *       超出 `N` 的索引；实测断言覆盖了 `N = 100` 这个非整倍数情形。
 * @note 头文件而非 src/：模板不能放在 .cpp 里（参见 ADR-0019）。
 */

#include <kernel/lib/core_optional.hpp>
#include <kernel/lib/types.hpp>

namespace kernel::lib {

template <usize N>
class Bitmap {
public:
    /// @brief 位图的总位数 `N`（不是字数）。
    static constexpr usize size() noexcept { return N; }

    /// @brief 第 `i` 位是否已置 1（越界索引恒为 true，见类型头的 @invariant）。
    [[nodiscard]] constexpr bool test(usize i) const noexcept
    {
        return i >= N ? true : bit_is_set(i);          // 越界视为已占用
    }

    /**
     * @brief 把第 `i` 位置 1。
     * @param[in] i 位索引。
     * @note 越界时静默忽略而不是报错：这不是可预期失败，而是调用方的编程错误，
     *       因此由调用方自己 KASSERT（本类型不做检查也不 panic）。
     */
    constexpr void set(usize i) noexcept
    {
        if (i < N) { words_[i / 64] |= (1ull << (i % 64)); }
    }

    /// @brief 把第 `i` 位清 0；越界时静默忽略（理由同 `set`）。
    constexpr void clear(usize i) noexcept
    {
        if (i < N) { words_[i / 64] &= ~(1ull << (i % 64)); }
    }

    /// @brief 全部清 0（整个位图变成全空闲）。
    /// @note 只清有效的字：`Words` 已经把 `N` 向上取整到整字，
    ///       所以不会碰到数组之外。
    constexpr void clear_all() noexcept
    {
        for (usize w = 0; w < Words; ++w) { words_[w] = 0; }
    }

    /**
     * @brief 值为 0 的位数。
     * @return 空闲位数，只数 `i < N` 的那些位 —— 最后一个字的越界位不计入。
     * @note 这是 O(N) 的线性计数：调用点在热路径上要自己斟酌，
     *       本类型刻意不维护"已用计数"那份额外状态（少一份会失同步的状态）。
     */
    [[nodiscard]] constexpr usize count_clear() const noexcept
    {
        usize n = 0;
        for (usize i = 0; i < N; ++i) {
            if (!bit_is_set(i)) { ++n; }
        }
        return n;
    }

    /// @brief 是否一位都没用（全空闲）。
    [[nodiscard]] constexpr bool empty() const noexcept { return count_clear() == N; }
    /// @brief 是否已全部占用。
    [[nodiscard]] constexpr bool full() const noexcept { return count_clear() == 0; }

    /**
     * @brief 取第一个空闲位：置 1 并返回它的索引。
     * @return 成功返回该位的索引；全满时返回空 Optional。
     * @post 成功时该位已经置 1（"取"与"置"是同一个操作，不存在中间态）。
     */
    [[nodiscard]] constexpr Optional<usize> take_first_clear() noexcept
    {
        // 逐字找：先取反得到"空闲位集合"，命中率因此从"位为 0"变成"字不为全 1"。
        for (usize w = 0; w < Words; ++w) {
            u64 free_bits = ~words_[w];
            if (w == Words - 1) { free_bits &= valid_mask_of_last_word(); }
            if (free_bits != 0) {
                // ctzll 取最低的 1 位序号；它在参数为 0 时未定义，
                // 所以上面那个 free_bits != 0 的判空不能省。
                const usize bit = static_cast<usize>(__builtin_ctzll(free_bits));
                words_[w] |= (1ull << bit);
                return Optional<usize>{ w * 64 + bit };
            }
        }
        return Optional<usize>{};
    }

    /**
     * @brief 取连续 `n` 个空闲位：全部置 1 并返回起始索引。
     * @param[in] n 需要的连续位数。
     * @return 成功返回起始索引；找不到这样的连续段时返回空 Optional。
     * @pre   `n` 在 1 与 `N` 之间；`n == 0` 或 `n > N` 直接返回空（不是错误）。
     * @post 成功时这 `n` 位已经全部置 1。
     * @note 线性扫描而非位运算跳转：这个扩展点先按"现在就该留"的接口留出来，
     *       将来真要连续帧时不必改接口（参见 `01-vm` 的记载）。
     */
    [[nodiscard]] constexpr Optional<usize> take_run(usize n) noexcept
    {
        if (n == 0 || n > N) { return Optional<usize>{}; }

        // run 记当前连续空闲的长度，start 记这段的起点：长度达到 n 就整体置位，
        // 中途遇到已占用的位则把 run 归零、下次空闲时重新记起点。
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

/* ============ 纯粹性证明（参见 F2）============ */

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

/** @brief N 不是 64 的整数倍：越界位绝不能被分配出去 */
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

/** @brief 非整倍数的边界：N = 1 / 64 / 65 */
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

/** @brief 连续段：跨字边界也必须找得到 */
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

/** @brief 规模：32768 = 128 MiB / 4 KiB，是 `01-vm` 当时的用量；
 * 现在机器是 512 MiB，真实池子在 `phys.cpp` 里跟着 `RAM_SIZE` 走。
 * 这里保留 32768 作为算法证明的规模（证明的是 `take_run` 的语义，与池子多大无关）。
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
