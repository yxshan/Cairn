#include <kernel/arch/riscv64/pte.hpp>
#include <kernel/vm/address_space.hpp>

/**
 * @brief vm 的纯核心：映射标志（Map_flags）转成叶页表项的位。
 *
 * @resp   合法性判定（三种权限全无、W 而无 R 都非法）与位组合：
 *         V/A/D 恒置，R/W/X 按标志，G 与 U 二选一。
 * @nonresp 不碰页表内存、不分配帧、不做 TLB 维护（那些在 address_space.cpp）。
 * @onfail 非法标志组合返回 Map_err::Bad_flags；调用方（map/protect）把它
 *         原样翻译成上层的失败。
 *
 * @note 纯核心的纪律（F1，参见 tools/gates.py）：不出现 volatile、内联汇编、分配，
 *       也不调用 arch:: 的效果函数 —— 用到的 PteRead 等只是 arch 里的 constexpr
 *       常量，不是调用。
 * @note 为什么用户页与内核页在这里就分岔：G 是"全局映射"（跨 ASID 复用，
 *       换 satp 不刷新），用户页绝不能带；反过来用户页必须带 U，否则 S 模式
 *       之外的访问会被硬件拒掉。这条规则只在这里判一次，map 与 protect 共用。
 */
namespace kernel::vm {

namespace {

constexpr lib::Result<lib::u64, Map_err> pte_bits_impl(Map_flags f) noexcept
{
    /* 三种权限全无的页没有意义（也访问不了）：RISC-V 会把 V=1 且 R/W/X=0 的
     * 叶当成"指向下一级页表的指针"，于是它根本不是叶 —— 与其让它在下游
     * 变成一次莫名其妙的非叶遍历，不如在这里就判非法。 */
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

/**
 * @brief 把映射标志翻译成叶页表项的位。
 *
 * @param[in] f 请求的权限与归属（read/write/execute/user）。
 * @return 成功时返回叶 PTE 的位；失败返回 Bad_flags。
 *
 * @pre 无（本函数不碰任何状态，先判合法再组位）。
 * @post 成功的结果恒为合法叶：V=1、至少一个 R/W/X、且 U 与 G 互斥。
 * @post 失败时没有任何副作用 —— 判定全程只读参数。
 * @note 这是 map 与 protect 共用的唯一一份合法性判定，避免两处各判一遍而漂移。
 */
lib::Result<lib::u64, Map_err> pte_bits_for(Map_flags f) noexcept { return pte_bits_impl(f); }

/* ================= F2（参见 tools/gates.py）：纯粹性由 static_assert 证明 ================= */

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

/* 用户页不得带 G，且必须带 U */
static_assert(has_bits(pte_bits_impl(f_of(true, true, false, true)),
                       arch::PteValid | arch::PteAccessed | arch::PteDirty | arch::PteRead |
                       arch::PteWrite | arch::PteUser));
static_assert(!(pte_bits_impl(f_of(true, true, false, true)).value() & arch::PteGlobal));
static_assert(  pte_bits_impl(f_of(true, true, false, true)).value() & arch::PteUser);

/* 交叉性质：合法组合的结果一定是叶（R/W/X 至少一个为 1） */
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
/* 合法的 (read,write,execute) 三元组只有 5 个：
 *   R / X / RX / RW / RWX
 * （W 而无 R 非法；三者全无非法的空权限页；X 单独存在是合法的 —— RISC-V 允许只执行页。）
 * 每个三元组可带/不带 user，所以是 10 种。 */
static_assert(legal_count() == 10);

} // namespace kernel::vm
