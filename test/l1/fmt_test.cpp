/* L1（hosted）格式化测试 —— S6.1 的 L1 层，也是 V1 的验证手段。
 *
 * 与 `core_fmt.cpp` 里的 `static_assert` 的分工：
 *   static_assert 证明**编译期可求值**（F2 ⇒ 无副作用）；
 *   本文件验证**运行期行为**（同一批输入，外加不在常量表达式里的路径）。
 *
 * 本文件是**宿主**程序，可用宿主的标准库；被测代码仍以 `-nostdinc++` 编译。*/

#include <kernel/lib/core_fmt.hpp>

#include <cstdio>
#include <cstring>

namespace {

int g_failures = 0;

void expect_str(const char* what, const char* got, const char* want) noexcept
{
    if (std::strcmp(got, want) != 0) {
        std::printf("  ✗ %-22s got \"%s\" want \"%s\"\n", what, got, want);
        ++g_failures;
    } else {
        std::printf("  ✓ %-22s \"%s\"\n", what, got);
    }
}

void check_dec(kernel::lib::u64 v, const char* want) noexcept
{
    char buf[24]{};
    const auto r = kernel::lib::to_dec(kernel::lib::Span<char>{ buf, sizeof(buf) }, v);
    buf[r.written] = '\0';
    expect_str("to_dec", buf, want);
    if (r.truncated) { std::printf("  ✗ to_dec 意外截断\n"); ++g_failures; }
}

void check_hex(kernel::lib::u64 v, const char* want) noexcept
{
    char buf[24]{};
    const auto r = kernel::lib::to_hex(kernel::lib::Span<char>{ buf, sizeof(buf) }, v);
    buf[r.written] = '\0';
    expect_str("to_hex", buf, want);
    if (r.truncated) { std::printf("  ✗ to_hex 意外截断\n"); ++g_failures; }
}

void check_i64(kernel::lib::i64 v, const char* want) noexcept
{
    char buf[24]{};
    const auto r = kernel::lib::to_i64_dec(kernel::lib::Span<char>{ buf, sizeof(buf) }, v);
    buf[r.written] = '\0';
    expect_str("to_i64_dec", buf, want);
}

/* 边界：截断必须被报告，且不越界写（用哨兵字节验） */
void check_truncation() noexcept
{
    char buf[8];
    std::memset(buf, '#', sizeof(buf));
    const auto r = kernel::lib::to_dec(kernel::lib::Span<char>{ buf, 3 }, 123456);
    const bool guarded = (buf[3] == '#') && (buf[4] == '#');
    if (r.truncated && r.written == 3 && guarded) {
        std::printf("  ✓ %-22s truncated=1 written=3 且未越界\n", "截断保护");
    } else {
        std::printf("  ✗ %-22s truncated=%d written=%u guarded=%d\n",
                    "截断保护", r.truncated ? 1 : 0,
                    static_cast<unsigned>(r.written), guarded ? 1 : 0);
        ++g_failures;
    }
}

} // namespace

int main()
{
    std::printf("L1 格式化测试（V1 的 L1 验证手段）\n");

    check_dec(0, "0");
    check_dec(9, "9");
    check_dec(10, "10");
    check_dec(1'234'567, "1234567");
    check_dec(18'446'744'073'709'551'615ull, "18446744073709551615");

    check_hex(0, "0");
    check_hex(0xFu, "f");
    check_hex(0xDEAD'BEEFull, "deadbeef");
    check_hex(0xFFFF'FFFF'FFFF'FFFFull, "ffffffffffffffff");

    check_i64(0, "0");
    check_i64(-1, "-1");
    check_i64(-1234, "-1234");
    check_i64((-9'223'372'036'854'775'807ll - 1), "-9223372036854775808");

    check_truncation();

    if (g_failures == 0) {
        std::printf("  ✓ V1（L1）通过\n");
        return 0;
    }
    std::printf("  ✗ V1（L1）失败：%d 项\n", g_failures);
    return 1;
}
