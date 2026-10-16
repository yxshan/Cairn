/**
 * @brief L1（宿主）格式化测试：十进制、十六进制、带符号十进制与截断保护。
 *
 * @resp    验证整数转换在运行期的行为：各进制的典型值与边界值（含 u64 与 i64 的最大值）、
 *          以及缓冲区不够时是否报告截断且不越界写。
 * @nonresp 不证明转换的纯粹性（那是被测文件里的编译期断言的事），
 *          不测控制台输出与内核路径。
 * @onfail  任何一条不成立时把失败计数加一并在退出码上体现，由构建脚本判定失败。
 *
 * @note 与 `core_fmt.cpp` 里编译期断言的分工：那些 static_assert 证明编译期可求值
 *       （因而是无副作用的），本文件验证运行期行为（同一批输入，外加不在常量表达式里的路径）。
 * @note 本文件是宿主程序，可用宿主的标准库；被测代码仍以 `-nostdinc++` 等
 *       freestanding 旗标编译，因此两条路径的编译条件不同这一点是刻意的。
 * @see ADR-0021
 */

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
    /* 先用哨兵填满，再只给 3 字节的可用区：转换写完之后第 4、5 字节仍是哨兵，
     * 才说明它没有越过给定的长度。 */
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
