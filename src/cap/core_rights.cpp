#include <kernel/cap/rights.hpp>

/* cap 的纯核心（F1）。不出现 volatile、内联汇编、分配，也不调用 arch:: / dev::。*/

namespace kernel::cap {

namespace {

constexpr bool rights_covered_impl(u16 requested, u16 held) noexcept
{
    return (requested & static_cast<u16>(~held)) == 0;
}

constexpr u16 attenuate_impl(u16 held, u16 requested) noexcept
{
    return static_cast<u16>(held & requested);
}

constexpr u16 intersect_impl(u16 a, u16 b) noexcept
{
    return static_cast<u16>(a & b);
}

} // namespace

bool rights_covered(u16 requested, u16 held) noexcept
{
    return rights_covered_impl(requested, held);
}

u16 attenuate(u16 held, u16 requested) noexcept { return attenuate_impl(held, requested); }
u16 intersect(u16 a, u16 b) noexcept { return intersect_impl(a, b); }

/* ================= F2：C3 的编译期证明 ================= */

/* 核心不变式：`attenuate` 的结果**永远**被源覆盖 —— 这就是"派生不能放大"。 */
constexpr bool attenuate_never_exceeds_source(u16 held, u16 requested) noexcept
{
    return rights_covered_impl(attenuate_impl(held, requested), held);
}
static_assert(attenuate_never_exceeds_source(0x0, 0xF));
static_assert(attenuate_never_exceeds_source(0xF, 0xF));
static_assert(attenuate_never_exceeds_source(0x5, 0xF));
static_assert(attenuate_never_exceeds_source(0xF, 0x0));
static_assert(attenuate_never_exceeds_source(0xFFFF, 0xFFFF));

/* 0 是吸收元：衰减到 0 之后再也回不去 */
static_assert(attenuate_impl(0, 0xFFFF) == 0);
static_assert(attenuate_impl(attenuate_impl(0xF, 0x3), 0xF) == 0x3);

/* 覆盖检查的边界 */
static_assert( rights_covered_impl(0, 0));
static_assert( rights_covered_impl(0x0, 0xF));
static_assert( rights_covered_impl(0xF, 0xF));
static_assert(!rights_covered_impl(0xF, 0x0));
static_assert(!rights_covered_impl(0x2, 0x1));
static_assert( rights_covered_impl(0x1, 0x3));

/* 交集对称、有界、幂等 */
constexpr bool intersect_is_bounded(u16 a, u16 b) noexcept
{
    return rights_covered_impl(intersect_impl(a, b), a) &&
           rights_covered_impl(intersect_impl(a, b), b);
}
static_assert(intersect_is_bounded(0xF, 0x3));
static_assert(intersect_is_bounded(0x0, 0xF));
static_assert(intersect_is_bounded(0xAAAA, 0x5555));
static_assert(intersect_impl(0xF, 0x3) == intersect_impl(0x3, 0xF));
static_assert(attenuate_impl(attenuate_impl(0xF, 0x6), 0x6) == 0x6);

} // namespace kernel::cap
