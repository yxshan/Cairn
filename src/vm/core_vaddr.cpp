#include <kernel/vm/core_vaddr.hpp>

/**
 * @brief vm 的纯核心：Sv39 虚拟地址的分解、合成与规范化。
 *
 * @resp   把 64 位虚拟地址拆成 (vpn2, vpn1, vpn0, offset) 的算术、它的逆运算、
 *         规范形判定与规范化，以及"这些算术确实成立"的编译期断言。
 * @nonresp 不碰页表、不碰页表项的位域（位域归 arch，参见 S3.1 的分工），
 *         不分配内存、不做任何 I/O。
 * @onfail 本文件全是 constexpr 纯函数，运行期没有失败路径；
 *         唯一的失败模式是算术写错，由编译期的 static_assert 直接拦下。
 *
 * @note 为什么边界画在这里：本接口的形状来自标准附录 E.1 的样例 —— 逐字实现，
 *       使标准与代码可以逐条对照（下面每一组断言就是那些条目）。
 * @note 纯核心的纪律（F1，参见 tools/gates.py）：不出现 volatile、内联汇编、分配，
 *       也不调用 arch:: / dev::，因此本文件可以交给宿主编译器求值。
 */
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

/* 低 39 位（bit 0..38）。注意是 39 不是 38：Sv39 的 VPN[2] 是 VA[38:30]，
 * 所以 bit 38 属于页号，而不是"符号位之外"的位。
 * 本行初稿写成 0x3F_FFFF_FFFF（只有 38 位），被下面那条"下半天顶点"的往返
 * 断言抓了出来 —— 这两个常量多一位或少一位都会让往返性质失效。 */
constexpr lib::u64 k_low39_mask = 0x0000'007F'FFFF'FFFFull;
constexpr lib::u64 k_upper_fill = 0xFFFF'FFC0'0000'0000ull;

/* Sv39：bit 38 是符号位，bit 63:39 必须是它的符号扩展。
 * 把低 39 位还原成规范形 —— compose 与 canonicalize 共用这一条。 */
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

/**
 * @brief 把 64 位虚拟地址拆成 Sv39 的四个字段。
 *
 * @param[in] va 64 位虚拟地址；不必是规范形 —— 拆解只看低 39 位。
 * @return vpn* 各 9 位、offset 12 位；39 位以上的输入位被丢弃。
 *
 * @post 对规范形输入，compose(decompose(va)) 恒等于 va（见下面的往返断言）。
 * @note 非规范输入（bit 63:39 不等于 bit 38）在这里不报错：规范形的判定与修正
 *       是 is_canonical / canonicalize 的职责，拆解本身只是位运算。
 */
Vaddr decompose(lib::u64 va) noexcept { return decompose_impl(va); }

/**
 * @brief decompose 的逆运算：把四个字段拼回 64 位虚拟地址。
 *
 * @param[in] v 四个字段（39 位页号 + 12 位页内偏移）。
 * @return 按 bit 38 做符号扩展后的规范形地址。
 *
 * @post 结果恒为规范形：高 26 位要么全 0、要么全 1。
 * @note 符号扩展不是装饰：Sv39 下 (vpn2, vpn1, vpn0, offset) 本身不足以
 *       确定地址属于下半天还是上半天。
 */
lib::u64 compose(Vaddr v) noexcept { return compose_impl(v); }

/**
 * @brief Sv39 的规范形判定：bit 63:39 必须全等于 bit 38。
 *
 * @param[in] va 待判定的虚拟地址。
 * @return true 表示这是规范形地址，可以直接进页表遍历。
 *
 * @warning 非规范地址在 Sv39 下会触发页错误，而不是被悄悄纠正；
 *          所以"这个 va 能不能映射"必须先过这一条。
 */
bool is_canonical(lib::u64 va) noexcept { return is_canonical_impl(va); }

/**
 * @brief 把任意 64 位值规范化成 Sv39 的规范形地址。
 *
 * @param[in] va 任意 64 位值，允许是非规范形。
 * @return bit 38 为 0 时落到下半天，为 1 时落到上半天。
 *
 * @post is_canonical(canonicalize(va)) 恒为 true。
 * @post 规范化是幂等的：canonicalize(canonicalize(va)) == canonicalize(va)。
 * @post 规范形输入原样返回。
 */
lib::u64 canonicalize(lib::u64 va) noexcept { return canonicalize_impl(va); }

/* ================= F2（参见 tools/gates.py）：纯粹性由 static_assert 证明 ================= */

/* 标准附录 E.1 的逐字断言 —— 保留它，使标准与代码可以互相对照。 */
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
