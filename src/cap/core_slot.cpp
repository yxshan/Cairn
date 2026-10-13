#include <kernel/cap/space.hpp>

/* cap 的纯核心：槽位的判定（F1）。不出现 volatile、内联汇编、分配。*/

namespace kernel::cap {

namespace {

constexpr bool slot_grants_impl(Slot const& s, Kind k, u16 rights, u8 generic) noexcept
{
    if (!s.live) { return false; }                              // 已释放
    if (s.kind != k) { return false; }                          // 类型不符
    if (!lib::mask_subset_of(rights, s.rights)) { return false; } // C3：运行期闸门
    return lib::mask_subset_of(static_cast<u16>(generic), static_cast<u16>(s.generic));
}

constexpr bool gen_matches_impl(Slot const& s, u16 gen) noexcept { return s.gen == gen; }

} // namespace

bool slot_grants(Slot const& s, Kind k, u16 rights, u8 generic) noexcept
{
    return slot_grants_impl(s, k, rights, generic);
}

bool gen_matches(Slot const& s, u16 gen) noexcept { return gen_matches_impl(s, gen); }

/* ================= F2 ================= */

namespace {

constexpr Slot make(Kind k, u16 rights, u8 generic, bool live = true) noexcept
{
    Slot s{};
    s.kind = k; s.rights = rights; s.generic = generic; s.live = live;
    return s;
}

} // namespace

/* 活着 + 类型相符 + 权利被覆盖 —— 三者缺一不可 */
static_assert( slot_grants_impl(make(Kind::Frame, 0xF, 0x3), Kind::Frame, 0x1, 0x1));
static_assert( slot_grants_impl(make(Kind::Frame, 0xF, 0x3), Kind::Frame, 0xF, 0x3));
static_assert(!slot_grants_impl(make(Kind::Frame, 0xF, 0x3), Kind::Frame, 0x10, 0x1));  // 越权
static_assert(!slot_grants_impl(make(Kind::Frame, 0x1, 0x3), Kind::Frame, 0x2, 0x1));  // 越权
static_assert( slot_grants_impl(make(Kind::Frame, 0x1, 0x3), Kind::Frame, 0x0, 0x1));  // 请求 0 恒可
static_assert(!slot_grants_impl(make(Kind::File, 0xF, 0x3), Kind::Frame, 0x1, 0x1));   // 类型不符
static_assert(!slot_grants_impl(make(Kind::Frame, 0xF, 0x3, false), Kind::Frame, 0x1, 0x1)); // 已释放

/* 通用层同样受 C3 约束 */
static_assert( slot_grants_impl(make(Kind::Frame, 0x1, 0x3), Kind::Frame, 0x1, 0x1));
static_assert(!slot_grants_impl(make(Kind::Frame, 0x1, 0x1), Kind::Frame, 0x1, 0x2));  // 通用层越权

/* 代数 */
static_assert( gen_matches_impl(make(Kind::Frame, 0x1, 0x0), 1));
static_assert(!gen_matches_impl(make(Kind::Frame, 0x1, 0x0), 2));

} // namespace kernel::cap
