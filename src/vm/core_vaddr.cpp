#include <kernel/vm/core_vaddr.hpp>

/* vm 的纯核心（F1）。
 * 不出现 volatile、内联汇编、分配，也不调用 arch:: / dev::。*/

namespace kernel::vm {

namespace {

constexpr lib::u64 k_index_mask = 0x1FFull;
constexpr lib::u64 k_offset_mask = 0xFFFull;

constexpr Vaddr decompose_impl(lib::u64 va) noexcept
{
    return Vaddr{
        .vpn2   = static_cast<lib::u16>((va >> 30) & k_index_mask),
        .vpn1   = static_cast<lib::u16>((va >> 21) & k_index_mask),
        .vpn0   = static_cast<lib::u16>((va >> 12) & k_index_mask),
        .offset = static_cast<lib::u16>(va & k_offset_mask),
    };
}

/* 低 **39** 位（bit 0..38）。注意是 39 不是 38 ——
 * Sv39 的 VPN[2] 是 VA[38:30]，所以 bit 38 属于页号而不是符号位之外的位。
 * （本行初稿写成 0x3F_FFFF_FFFF（38 位），被下面那条 assert 抓出来了。） */
constexpr lib::u64 k_low39_mask = 0x0000'007F'FFFF'FFFFull;
constexpr lib::u64 k_upper_fill = 0xFFFF'FFC0'0000'0000ull;

/* Sv39：bit 38 是**符号位**，bit 63:39 必须是它的符号扩展。
 * 把低 39 位还原成规范形 —— `compose` 与 `canonicalize` 共用这一条。 */
constexpr lib::u64 sign_extend_39(lib::u64 low39) noexcept
{
    return ((low39 >> 38) & 1ull) != 0 ? (low39 | k_upper_fill) : (low39 & k_low39_mask);
}

constexpr lib::u64 compose_impl(Vaddr v) noexcept
{
    const lib::u64 low = (static_cast<lib::u64>(v.vpn2) << 30) |
                         (static_cast<lib::u64>(v.vpn1) << 21) |
                         (static_cast<lib::u64>(v.vpn0) << 12) |
                         static_cast<lib::u64>(v.offset);
    return sign_extend_39(low);
}

constexpr bool is_canonical_impl(lib::u64 va) noexcept
{
    const lib::u64 hi = va >> 38;
    return hi == 0 || hi == ((1ull << 26) - 1);   // 高 26 位全 0 或全 1
}

constexpr lib::u64 canonicalize_impl(lib::u64 va) noexcept
{
    return sign_extend_39(va & k_low39_mask);
}

} // namespace

Vaddr decompose(lib::u64 va) noexcept { return decompose_impl(va); }
lib::u64 compose(Vaddr v) noexcept { return compose_impl(v); }
bool is_canonical(lib::u64 va) noexcept { return is_canonical_impl(va); }
lib::u64 canonicalize(lib::u64 va) noexcept { return canonicalize_impl(va); }

/* ================= F2：纯粹性由 static_assert 证明 ================= */

/* 标准附录 E.1 的**逐字断言** —— 保留它，使标准与代码可互相对照。 */
static_assert(decompose_impl(0x0000'0000'8020'0000ull).vpn2 == 2);
static_assert(decompose_impl(0x0000'0000'8020'0000ull).vpn1 == 1);
static_assert(decompose_impl(0x0000'0000'8020'0000ull).vpn0 == 0);
static_assert(decompose_impl(0x0000'0000'8020'0000ull).offset == 0);

/* M0-2 的蹦床页：VA 0xFFFF_FFE0_8020_0000 —— 分解结果必须与建页表时的算术一致 */
static_assert(decompose_impl(0xFFFF'FFE0'8020'0000ull).vpn2 == 386);
static_assert(decompose_impl(0xFFFF'FFE0'8020'0000ull).vpn1 == 1);
static_assert(decompose_impl(0xFFFF'FFE0'8020'0000ull).vpn0 == 0);

/* MMIO 窗口的根索引 */
static_assert(decompose_impl(0xFFFF'FFC0'0000'0000ull).vpn2 == 256);
/* PLIC 的内核映射：MMIO_BASE + 0x0C00_0000 */
static_assert(decompose_impl(0xFFFF'FFC0'0C00'0000ull).vpn2 == 256);

/* 边界 */
static_assert(decompose_impl(0).vpn2 == 0 && decompose_impl(0).offset == 0);
static_assert(decompose_impl(0xFFFull).offset == 0xFFF);
static_assert(decompose_impl(0x1000ull).vpn0 == 1 && decompose_impl(0x1000ull).offset == 0);

/* 往返性质：对一组有代表性的 va，compose(decompose(va)) == va */
constexpr bool roundtrip(lib::u64 va) noexcept
{
    return compose_impl(decompose_impl(va)) == va;
}
static_assert(roundtrip(0));
static_assert(roundtrip(0x0000'0000'8020'0000ull));
static_assert(roundtrip(0x0000'0000'7FFF'FFFFull));
static_assert(roundtrip(0xFFFF'FFE0'8020'0000ull));
static_assert(roundtrip(0xFFFF'FFC0'0C00'0000ull));
static_assert(roundtrip(0x0000'003F'FFFF'FFFFull));       // 下半天顶点

/* 规范形 */
static_assert( is_canonical_impl(0));
static_assert( is_canonical_impl(0x0000'003F'FFFF'FFFFull));
static_assert( is_canonical_impl(0xFFFF'FFC0'0000'0000ull));
static_assert( is_canonical_impl(0xFFFF'FFFF'FFFF'FFFFull));
static_assert( is_canonical_impl(0xFFFF'FFE0'8020'0000ull));
static_assert(!is_canonical_impl(0x0000'0040'0000'0000ull));   // 越过下半天顶点
static_assert(!is_canonical_impl(0x0000'0080'0000'0000ull));
static_assert(!is_canonical_impl(0x0000'0100'0000'0000ull));

/* 规范化：非规范输入按 bit 38 落到对应半天；规范输入不变 */
static_assert(canonicalize_impl(0x0000'0040'0000'0000ull) == 0xFFFF'FFC0'0000'0000ull);
static_assert(canonicalize_impl(0xFFFF'FFE0'8020'0000ull) == 0xFFFF'FFE0'8020'0000ull);
static_assert(canonicalize_impl(0x0000'0000'0C00'0000ull) == 0x0000'0000'0C00'0000ull);

/* 幂等：规范化两次等于一次 */
static_assert(canonicalize_impl(canonicalize_impl(0x0000'0040'0000'0000ull)) ==
              canonicalize_impl(0x0000'0040'0000'0000ull));
/* 规范形的值经规范化不变 */
static_assert(canonicalize_impl(0xFFFF'FFC0'0C00'0000ull) == 0xFFFF'FFC0'0C00'0000ull);
/* 规范性可由 is_canonical 复核 */
static_assert(is_canonical_impl(canonicalize_impl(0x1234'5678'9ABCull)));
static_assert(is_canonical_impl(k_upper_fill));

} // namespace kernel::vm
