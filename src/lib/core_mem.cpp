#include <kernel/lib/core_mem.hpp>

/**
 * @brief 内存原语的纯核心：填充、复制、可重叠移动、比较，以及它们的 C ABI 垫片。
 *
 * @resp    逐字节实现 fill / copy / move / compare，并把它们按 C ABI 暴露成
 *          memset / memcpy / memmove / memcmp。move 的移动方向由地址高低决定。
 * @nonresp 不做堆分配、不做引用计数、不认识页表（那是 vm 的事）；
 *          长度超出两者较短一方时只处理较短的那一段，不报告。
 * @onfail  没有失败路径：不返回错误码、不 panic。n = 0 时不得读写任何字节。
 *
 * @warning 递归风险：clang 会把「逐字节循环」识别成惯用法并替换为对 memcpy 的调用 ——
 *          如果这段代码本身就叫 memcpy，就会自己调自己。
 *          编译旗标里的 -ffreestanding 已使 clang 不把这些函数当内建
 *          （可对照本文件编译后的反汇编核对）。
 *          每次改动本文件后，都应确认 memcpy 内部没有 call memcpy。
 * @note 纯核心约束：不出现 volatile、内联汇编、分配，也不调用 arch:: / dev::。
 * @see ADR-0019
 */

namespace kernel::lib {

namespace {

constexpr void fill_impl(u8* dst, usize n, u8 value) noexcept
{
    for (usize i = 0; i < n; ++i) { dst[i] = value; }
}

constexpr void copy_impl(u8* dst, const u8* src, usize n) noexcept
{
    for (usize i = 0; i < n; ++i) { dst[i] = src[i]; }
}

/* 移动的方向不能随便选：源与目标重叠时，前向只会安全地覆盖尚未读到的字节（dst < src），
 * 反向同理。选错方向会把源数据先踩掉，复制出来的是被污染的内容。 */
constexpr void move_impl(u8* dst, const u8* src, usize n) noexcept
{
    if (dst == src || n == 0) { return; }
    if (dst < src) {
        for (usize i = 0; i < n; ++i) { dst[i] = src[i]; }          // 前向安全
    } else {
        for (usize i = n; i > 0; --i) { dst[i - 1] = src[i - 1]; }  // 后向安全
    }
}

/* 返回首个不同字节的差值而不是 1/-1：调用方（memcmp 的语义）要求有符号结果，
 * 用差值省一次分支，也不丢失「差多少」这点信息。 */
constexpr i32 compare_impl(const u8* a, const u8* b, usize n) noexcept
{
    for (usize i = 0; i < n; ++i) {
        if (a[i] != b[i]) { return static_cast<i32>(a[i]) - static_cast<i32>(b[i]); }
    }
    return 0;
}

/* 取两者长度的较小值 —— copy / compare 的共同前置。
 * 之所以取短不取长：越界读写比「少复制几个字节」严重得多。 */
constexpr usize min_usize(usize a, usize b) noexcept { return a < b ? a : b; }

} // namespace

void fill(Span<u8> dst, u8 value) noexcept { fill_impl(dst.data(), dst.size(), value); }
void copy(Span<u8> dst, Span<const u8> src) noexcept
{
    copy_impl(dst.data(), src.data(), min_usize(dst.size(), src.size()));
}
void move(Span<u8> dst, Span<const u8> src) noexcept
{
    move_impl(dst.data(), src.data(), min_usize(dst.size(), src.size()));
}
i32 compare(Span<const u8> a, Span<const u8> b) noexcept
{
    return compare_impl(a.data(), b.data(), min_usize(a.size(), b.size()));
}

/* ---- C ABI 垫片 ----
 * void* 到 u8* 用 static_cast：这是标准允许的转换，不是 reinterpret_cast
 * （后者被限制在 arch 目录内，这里用了门禁会拦）。
 * 长度参数类型用 unsigned long（LP64 下即 64 位），与 C ABI 一致。 */

extern "C" void* memset(void* dst, int c, unsigned long n) noexcept
{
    fill_impl(static_cast<u8*>(dst), n, static_cast<u8>(c));
    return dst;
}

extern "C" void* memcpy(void* dst, const void* src, unsigned long n) noexcept
{
    copy_impl(static_cast<u8*>(dst), static_cast<const u8*>(src), n);
    return dst;
}

extern "C" void* memmove(void* dst, const void* src, unsigned long n) noexcept
{
    move_impl(static_cast<u8*>(dst), static_cast<const u8*>(src), n);
    return dst;
}

extern "C" int memcmp(const void* a, const void* b, unsigned long n) noexcept
{
    return compare_impl(static_cast<const u8*>(a), static_cast<const u8*>(b), n);
}

/* 编译期证明：原语的行为与边界。
 * 这些断言在宿主编译器上求值，因此原语一旦被改坏，编译就通不过。 */

namespace {

constexpr bool fill_works() noexcept
{
    u8 buf[4]{ 1, 2, 3, 4 };
    fill_impl(buf, sizeof(buf), 0xAB);
    return buf[0] == 0xAB && buf[3] == 0xAB;
}
static_assert(fill_works());

constexpr bool copy_works() noexcept
{
    const u8 src[3]{ 7, 8, 9 };
    u8 dst[3]{};
    copy_impl(dst, src, 3);
    return dst[0] == 7 && dst[1] == 8 && dst[2] == 9;
}
static_assert(copy_works());

/* 重叠：后向复制必须正确 */
constexpr bool move_backward_overlap() noexcept
{
    u8 buf[6]{ 1, 2, 3, 4, 5, 6 };
    move_impl(buf + 2, buf, 4);              // 期望 1,2,1,2,3,4
    return buf[0] == 1 && buf[1] == 2 && buf[2] == 1 && buf[3] == 2 && buf[4] == 3 && buf[5] == 4;
}
static_assert(move_backward_overlap());

/* 重叠：前向复制必须正确 */
constexpr bool move_forward_overlap() noexcept
{
    u8 buf[6]{ 1, 2, 3, 4, 5, 6 };
    move_impl(buf, buf + 2, 4);              // 期望 3,4,5,6,5,6
    return buf[0] == 3 && buf[1] == 4 && buf[2] == 5 && buf[3] == 6 && buf[4] == 5 && buf[5] == 6;
}
static_assert(move_forward_overlap());

/* 同一区域：无操作 */
constexpr bool move_self() noexcept
{
    u8 buf[2]{ 9, 8 };
    move_impl(buf, buf, 2);
    return buf[0] == 9 && buf[1] == 8;
}
static_assert(move_self());

constexpr bool compare_works() noexcept
{
    const u8 a[3]{ 1, 2, 3 };
    const u8 b[3]{ 1, 2, 4 };
    const u8 c[3]{ 1, 2, 3 };
    return compare_impl(a, b, 3) < 0 && compare_impl(b, a, 3) > 0 && compare_impl(a, c, 3) == 0;
}
static_assert(compare_works());

/* n = 0 时不得读写任何字节：sentinel 值原样保留才说明真的没碰内存 */
constexpr bool zero_length() noexcept
{
    u8 dst[1]{ 0x5A };
    const u8 src[1]{ 0xFF };
    copy_impl(dst, src, 0);
    fill_impl(dst, 0, 0x11);
    return dst[0] == 0x5A && compare_impl(dst, src, 0) == 0;
}
static_assert(zero_length());

} // namespace

} // namespace kernel::lib
