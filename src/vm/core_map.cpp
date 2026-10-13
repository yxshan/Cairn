#include <kernel/arch/riscv64/pte.hpp>
#include <kernel/vm/address_space.hpp>

/* vm 的纯核心：映射标志 → PTE 位（F1）。
 * 不出现 volatile、内联汇编、分配，也不调用 arch:: 的**效果**函数
 * （用到的 `PteRead` 等只是 `arch` 里的 `constexpr` 常量，不是调用）。*/

namespace kernel::vm {

namespace {

constexpr lib::Result<lib::u64, Map_err> pte_bits_impl(Map_flags f) noexcept
{
    /* 三种权限全无的页没有意义（也访问不了） */
    if (!f.read && !f.write && !f.execute) {
        return lib::Result<lib::u64, Map_err>{ lib::unexpected(Map_err::Bad_flags) };
    }
    /* RISC-V 规范：W 蕴含 R（不存在"只写"的页） */
    if (f.write && !f.read) {
        return lib::Result<lib::u64, Map_err>{ lib::unexpected(Map_err::Bad_flags) };
    }

    lib::u64 bits = arch::PteValid | arch::PteAccessed | arch::PteDirty;
    if (f.read)    { bits |= arch::PteRead; }
    if (f.write)   { bits |= arch::PteWrite; }
    if (f.execute) { bits |= arch::PteExecute; }

    /* 用户页不标 G（G 是"全局映射"，跨 ASID 复用）；内核页标 G。 */
    bits |= f.user ? arch::PteUser : arch::PteGlobal;
    return lib::Result<lib::u64, Map_err>{ bits };
}

} // namespace

lib::Result<lib::u64, Map_err> pte_bits_for(Map_flags f) noexcept { return pte_bits_impl(f); }

/* ================= F2：纯粹性由 static_assert 证明 ================= */

namespace {

constexpr Map_flags f_of(bool r, bool w, bool x, bool u) noexcept
{
    return Map_flags{ r, w, x, u };
}

constexpr bool is_err(lib::Result<lib::u64, Map_err> const& r, Map_err e) noexcept
{
    return !r.has_value() && r.error() == e;
}

constexpr bool has_bits(lib::Result<lib::u64, Map_err> const& r, lib::u64 want) noexcept
{
    return r.has_value() && r.value() == want;
}

} // namespace

/* 非法组合 */
static_assert(is_err(pte_bits_impl(f_of(false, false, false, false)), Map_err::Bad_flags));
static_assert(is_err(pte_bits_impl(f_of(false, true,  false, false)), Map_err::Bad_flags));  // W 而
                                                                                            // 无 R
static_assert(is_err(pte_bits_impl(f_of(false, true,  false, true)),  Map_err::Bad_flags));

/* 内核只读：V|A|D|R|G */
static_assert(has_bits(pte_bits_impl(f_of(true, false, false, false)),
                       arch::PteValid | arch::PteAccessed | arch::PteDirty | arch::PteRead |
                       arch::PteGlobal));

/* 内核读写：+W */
static_assert(has_bits(pte_bits_impl(f_of(true, true, false, false)),
                       arch::PteValid | arch::PteAccessed | arch::PteDirty | arch::PteRead |
                       arch::PteWrite | arch::PteGlobal));

/* 内核可执行只读 */
static_assert(has_bits(pte_bits_impl(f_of(true, false, true, false)),
                       arch::PteValid | arch::PteAccessed | arch::PteDirty | arch::PteRead |
                       arch::PteExecute | arch::PteGlobal));

/* 用户页**不得**带 G，且必须带 U */
static_assert(has_bits(pte_bits_impl(f_of(true, true, false, true)),
                       arch::PteValid | arch::PteAccessed | arch::PteDirty | arch::PteRead |
                       arch::PteWrite | arch::PteUser));
static_assert(!(pte_bits_impl(f_of(true, true, false, true)).value() & arch::PteGlobal));
static_assert(  pte_bits_impl(f_of(true, true, false, true)).value() & arch::PteUser);

/* 交叉性质：合法组合的结果**一定是叶**（R/W/X 至少一个为 1） */
constexpr bool all_legal_are_leaves() noexcept
{
    for (unsigned r = 0; r < 2; ++r) {
        for (unsigned w = 0; w < 2; ++w) {
            for (unsigned x = 0; x < 2; ++x) {
                for (unsigned u = 0; u < 2; ++u) {
                    const auto res = pte_bits_impl(f_of(r != 0, w != 0, x != 0, u != 0));
                    if (res.has_value() && !arch::pte_is_leaf(res.value())) { return false; }
                    if (res.has_value() && !arch::pte_is_valid(res.value())) { return false; }
                    /* 用户位必须与服务端一致 */
                    if (res.has_value() && arch::pte_is_user(res.value()) != (u != 0)) {
                        return false;
                    }
                }
            }
        }
    }
    return true;
}
static_assert(all_legal_are_leaves());

/* 穷举 16 种组合：恰好 10 种合法 */
constexpr int legal_count() noexcept
{
    int n = 0;
    for (unsigned r = 0; r < 2; ++r) {
        for (unsigned w = 0; w < 2; ++w) {
            for (unsigned x = 0; x < 2; ++x) {
                for (unsigned u = 0; u < 2; ++u) {
                    if (pte_bits_impl(f_of(r != 0, w != 0, x != 0, u != 0)).has_value()) { ++n; }
                }
            }
        }
    }
    return n;
}
/* 合法的 (read,write,execute) 三元组只有 **5** 个：
 *   R / X / RX / RW / RWX
 * （`W` 而无 `R` 非法；三者全无非法的空权限页；`X` 单独存在是合法的——RISC-V 允许只执行页。）
 * 每个三元组可带/不带 user ⇒ **10** 种。 */
static_assert(legal_count() == 10);

} // namespace kernel::vm
