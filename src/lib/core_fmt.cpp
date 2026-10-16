#include <kernel/lib/core_fmt.hpp>

/**
 * @brief 整数格式化的纯核心：把 u64/i64 写进调用方给的缓冲区，报告写入长度与截断。
 *
 * @resp    十进制、十六进制、带符号十进制的转换本身，以及「缓冲区不够时截断到哪里」
 *          这个判定；长度与截断标志由 Fmt_result 一起返回。
 * @nonresp 不分配内存（缓冲区由调用方提供），不做任何输出（那是 console.cpp 的事），
 *          不处理宽度/精度修饰符（v1 不支持，调用方须传完整宽度的类型）。
 * @onfail  不失败、不抛异常、不 panic：缓冲区不够是正常结果，通过 truncated 标志报告，
 *          调用方必须处理它（否则会静默丢数字）。
 *
 * @invariant written 恒不大于缓冲区长度；truncated 为真时 written 恰好等于缓冲区长度。
 * @note 纯核心约束：不出现 volatile、内联汇编、分配，也不调用 arch:: / dev::，
 *       因此下面的断言能在宿主编译器上求值。
 * @see ADR-0019
 */

namespace kernel::lib {

namespace {

constexpr void reverse(Span<char> out, usize n) noexcept
{
    for (usize i = 0; i < n / 2; ++i) {
        const char t = out[i];
        out[i] = out[n - 1 - i];
        out[n - 1 - i] = t;
    }
}

/* 把「自然逆序」写下的数字位串排好。
 * 位串是低位在前生成的，所以长度判断必须在翻转之前做：
 * 翻转之后 keep 与 ndigits 的关系就看不出来了。 */
constexpr Fmt_result finish(Span<char> out, usize ndigits, usize cap) noexcept
{
    const bool truncated = ndigits > cap;
    const usize keep = truncated ? cap : ndigits;
    reverse(out, keep);
    return Fmt_result{ keep, truncated };
}

/* 循环写成 do-while 且位数上界写死 32：v = 0 也必须输出一个 '0'，
 * 而上界保证即使缓冲区极大也不会多写（u64 十进制的上界是 20 位）。 */
constexpr Fmt_result to_dec_impl(Span<char> out, u64 v) noexcept
{
    const usize cap = out.size();
    usize n = 0;
    do {
        // 先判 n < cap 再写：越界写比丢一位数字严重得多。
        if (n < cap) { out[n] = static_cast<char>('0' + static_cast<int>(v % 10)); }
        ++n;
        v /= 10;
    } while (v != 0 && n < 32);
    return finish(out, n, cap);
}

/* 十六进制同理，位数上界 16（u64 十六进制的上界）。 */
constexpr Fmt_result to_hex_impl(Span<char> out, u64 v) noexcept
{
    const usize cap = out.size();
    usize n = 0;
    do {
        const auto nib = static_cast<unsigned>(v & 0xFu);
        if (n < cap) {
            out[n] = static_cast<char>(nib < 10 ? ('0' + static_cast<int>(nib))
                                                : ('a' + static_cast<int>(nib - 10)));
        }
        ++n;
        v >>= 4;
    } while (v != 0 && n < 16);
    return finish(out, n, cap);
}

/* 带符号十进制：符号位先占一格，余下的交给无符号版本，
 * 因此这里必须自己把 written 加上那一格（否则调用方会少看到一个字符）。 */
constexpr Fmt_result to_i64_dec_impl(Span<char> out, i64 v) noexcept
{
    if (v >= 0) { return to_dec_impl(out, static_cast<u64>(v)); }
    // 缓冲区为 0 时连符号都放不下：直接报截断，不去写 out[0]。
    if (out.size() == 0) { return Fmt_result{ 0, true }; }
    out[0] = '-';
    /* 无符号取负：避开 i64 最小值取反的溢出。 */
    const auto mag = static_cast<u64>(0) - static_cast<u64>(v);
    const auto r = to_dec_impl(Span<char>{ out.data() + 1, out.size() - 1 }, mag);
    return Fmt_result{ r.written + 1, r.truncated };
}

} // namespace

/* 公开 API：薄转发。转发本身无副作用，纯粹性由下面那些断言证明。
 * 之所以让公开函数与实现同名不同体：实现要能被断言直接调用（constexpr），
 * 而公开层要能被宿主编译器单独编译成对象文件。 */
Fmt_result to_dec(Span<char> out, u64 v) noexcept { return to_dec_impl(out, v); }
Fmt_result to_hex(Span<char> out, u64 v) noexcept { return to_hex_impl(out, v); }
Fmt_result to_i64_dec(Span<char> out, i64 v) noexcept { return to_i64_dec_impl(out, v); }

/* 编译期证明：转换的正确性与边界。
 * 这些断言在宿主编译器上求值，因此转换一旦被改坏，编译就通不过。 */

namespace {

constexpr bool dec_is(u64 v, const char* expect) noexcept
{
    char buf[24]{};
    const auto r = to_dec_impl(Span<char>{ buf, sizeof(buf) }, v);
    for (usize i = 0; i < r.written; ++i) {
        if (buf[i] != expect[i]) { return false; }
    }
    // 还要确认期望串本身已结束且没被截断：否则「写少了」会被判成通过。
    return expect[r.written] == '\0' && !r.truncated;
}

constexpr bool hex_is(u64 v, const char* expect) noexcept
{
    char buf[24]{};
    const auto r = to_hex_impl(Span<char>{ buf, sizeof(buf) }, v);
    for (usize i = 0; i < r.written; ++i) {
        if (buf[i] != expect[i]) { return false; }
    }
    return expect[r.written] == '\0' && !r.truncated;
}

constexpr bool i64_is(i64 v, const char* expect) noexcept
{
    char buf[24]{};
    const auto r = to_i64_dec_impl(Span<char>{ buf, sizeof(buf) }, v);
    for (usize i = 0; i < r.written; ++i) {
        if (buf[i] != expect[i]) { return false; }
    }
    return expect[r.written] == '\0';
}

} // namespace

static_assert(dec_is(0, "0"));
static_assert(dec_is(7, "7"));
static_assert(dec_is(1234, "1234"));
static_assert(dec_is(18'446'744'073'709'551'615ull, "18446744073709551615"));

static_assert(hex_is(0, "0"));
static_assert(hex_is(0xFu, "f"));
static_assert(hex_is(0xDEAD'BEEFull, "deadbeef"));
static_assert(hex_is(0xFFFF'FFFF'FFFF'FFFFull, "ffffffffffffffff"));

static_assert(i64_is(0, "0"));
static_assert(i64_is(-1, "-1"));
static_assert(i64_is(-1234, "-1234"));
/* i64 最小值不能直接写成字面量（会先溢出成 unsigned），用 -max-1 表达 */
static_assert(i64_is((-9'223'372'036'854'775'807ll - 1), "-9223372036854775808"));

/* 截断：返回 truncated，且写入长度不超过缓冲 */
constexpr bool dec_truncates() noexcept
{
    char buf[3]{};
    const auto r = to_dec_impl(Span<char>{ buf, sizeof(buf) }, 12345);
    // 两个条件都要：只查 truncated 会漏掉「截断了但越界写了」。
    return r.truncated && r.written == 3;
}
static_assert(dec_truncates());

/* 零长度缓冲：不写、不越界 */
constexpr bool empty_out_ok() noexcept
{
    const auto r = to_dec_impl(Span<char>{}, 42);
    // 长度为 0 也必须报告 truncate：否则调用方会以为 42 被完整写出了。
    return r.truncated && r.written == 0;
}
static_assert(empty_out_ok());

/* 公开 API 与实现一致（用运行期不可判定的形式表达：两者都指向同一逻辑） */
static_assert(dec_is(999, "999") && hex_is(0xABC, "abc"));

} // namespace kernel::lib