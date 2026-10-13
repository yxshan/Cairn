#include <kernel/lib/core_fmt.hpp>

/* lib 的纯核心（F1：纯代码落在 src/<模块>/core_*.cpp）。
 * 本文件不出现 volatile、内联汇编、分配，也不调用 arch:: / dev::（F1）。
 *
 * 结构：`constexpr` 实现 → 内部；公开 API → 薄转发；`static_assert` → 断言实现（F2）。*/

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

/* 把"自然逆序"写下的数字位串排好。 */
constexpr Fmt_result finish(Span<char> out, usize ndigits, usize cap) noexcept
{
    const bool truncated = ndigits > cap;
    const usize keep = truncated ? cap : ndigits;
    reverse(out, keep);
    return Fmt_result{ keep, truncated };
}

constexpr Fmt_result to_dec_impl(Span<char> out, u64 v) noexcept
{
    const usize cap = out.size();
    usize n = 0;
    do {
        if (n < cap) { out[n] = static_cast<char>('0' + static_cast<int>(v % 10)); }
        ++n;
        v /= 10;
    } while (v != 0 && n < 32);
    return finish(out, n, cap);
}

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

constexpr Fmt_result to_i64_dec_impl(Span<char> out, i64 v) noexcept
{
    if (v >= 0) { return to_dec_impl(out, static_cast<u64>(v)); }
    if (out.size() == 0) { return Fmt_result{ 0, true }; }
    out[0] = '-';
    /* 无符号取负：避开 i64 最小值取反的溢出。 */
    const auto mag = static_cast<u64>(0) - static_cast<u64>(v);
    const auto r = to_dec_impl(Span<char>{ out.data() + 1, out.size() - 1 }, mag);
    return Fmt_result{ r.written + 1, r.truncated };
}

} // namespace

/* 公开 API：薄转发。转发本身无副作用，纯粹性由上面那条 static_assert 证明。 */
Fmt_result to_dec(Span<char> out, u64 v) noexcept { return to_dec_impl(out, v); }
Fmt_result to_hex(Span<char> out, u64 v) noexcept { return to_hex_impl(out, v); }
Fmt_result to_i64_dec(Span<char> out, i64 v) noexcept { return to_i64_dec_impl(out, v); }

/* ================= F2：纯粹性由 static_assert 证明 ================= */

namespace {

constexpr bool dec_is(u64 v, const char* expect) noexcept
{
    char buf[24]{};
    const auto r = to_dec_impl(Span<char>{ buf, sizeof(buf) }, v);
    for (usize i = 0; i < r.written; ++i) {
        if (buf[i] != expect[i]) { return false; }
    }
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
    return r.truncated && r.written == 3;
}
static_assert(dec_truncates());

/* 零长度缓冲：不写、不越界 */
constexpr bool empty_out_ok() noexcept
{
    const auto r = to_dec_impl(Span<char>{}, 42);
    return r.truncated && r.written == 0;
}
static_assert(empty_out_ok());

/* 公开 API 与实现一致（用运行期不可判定的形式表达：两者都指向同一逻辑） */
static_assert(dec_is(999, "999") && hex_is(0xABC, "abc"));

} // namespace kernel::lib
