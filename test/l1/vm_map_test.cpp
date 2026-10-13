/* L1（hosted）映射标志 → PTE 位 —— V4 的纯核心部分。
 *
 * 页表的**遍历**需要真实内存，只能在 L2 验；这里验的是**判定**：
 * 16 种标志组合里哪些合法、各产出什么位。**穷举，不抽查。** */

#include <kernel/arch/riscv64/pte.hpp>
#include <kernel/vm/address_space.hpp>

#include <cstdio>

namespace {

using kernel::lib::u64;
using kernel::vm::Map_err;
using kernel::vm::Map_flags;
using kernel::vm::pte_bits_for;

int g_failures = 0;

void check(bool cond, const char* what) noexcept
{
    if (cond) { std::printf("  ✓ %s\n", what); }
    else      { std::printf("  ✗ %s\n", what); ++g_failures; }
}

constexpr Map_flags f(bool r, bool w, bool x, bool u) noexcept { return Map_flags{ r, w, x, u }; }

} // namespace

/* 测试常量自校验（见 docs/verify/README.md 的约定）：穷举的样本空间就是 16 种 */
static_assert(sizeof(Map_flags) == 4, "Map_flags 应是四个 bool（各 1 字节）");

int main()
{
    std::printf("L1 映射标志 → PTE 位（V4 的纯核心部分）\n");

    /* ---- 穷举 16 种组合 ---- */
    int legal = 0;
    bool all_ok = true;
    for (unsigned r = 0; r < 2; ++r) {
        for (unsigned w = 0; w < 2; ++w) {
            for (unsigned x = 0; x < 2; ++x) {
                for (unsigned u = 0; u < 2; ++u) {
                    const auto res = pte_bits_for(f(r != 0, w != 0, x != 0, u != 0));
                    if (!res.has_value()) {
                        /* 非法：必须是"三种权限全无"或"W 而无 R" */
                        const bool none = (r == 0 && w == 0 && x == 0);
                        const bool wonly = (w != 0 && r == 0);
                        if (!none && !wonly) { all_ok = false; }
                        if (res.error() != Map_err::Bad_flags) { all_ok = false; }
                        continue;
                    }
                    ++legal;
                    const u64 b = res.value();

                    /* 合法者必须是有效的叶 */
                    if (!kernel::arch::pte_is_valid(b) || !kernel::arch::pte_is_leaf(b)) {
                        all_ok = false;
                    }
                    /* 权限位必须与请求**逐位一致**（不多不少） */
                    if (kernel::arch::pte_is_user(b) != (u != 0)) { all_ok = false; }
                    if (((b & kernel::arch::PteRead) != 0) != (r != 0)) { all_ok = false; }
                    if (((b & kernel::arch::PteWrite) != 0) != (w != 0)) { all_ok = false; }
                    if (((b & kernel::arch::PteExecute) != 0) != (x != 0)) { all_ok = false; }
                    /* G 当且仅当非用户 */
                    if (((b & kernel::arch::PteGlobal) != 0) != (u == 0)) { all_ok = false; }
                    /* A/D 必须预先置起（v1 不处理页错误） */
                    if ((b & (kernel::arch::PteAccessed | kernel::arch::PteDirty)) !=
                        (kernel::arch::PteAccessed | kernel::arch::PteDirty)) { all_ok = false; }
                }
            }
        }
    }
    check(legal == 10, "穷举 16 种：恰好 10 种合法（R/X/RX/RW/RWX 各 ×2 个 user 取值）");
    check(all_ok, "每一种合法组合的位都与请求逐位一致；非法组合都报 Bad_flags");

    /* ---- 具体值的定点检查 ---- */
    const auto krw = pte_bits_for(f(true, true, false, false));
    check(krw.has_value() &&
          krw.value() == (kernel::arch::PteValid | kernel::arch::PteAccessed |
                          kernel::arch::PteDirty | kernel::arch::PteRead |
                          kernel::arch::PteWrite | kernel::arch::PteGlobal),
          "内核 RW = V|A|D|R|W|G");

    const auto urw = pte_bits_for(f(true, true, false, true));
    check(urw.has_value() && (urw.value() & kernel::arch::PteUser) != 0 &&
          (urw.value() & kernel::arch::PteGlobal) == 0,
          "用户 RW 带 U 且**不带 G**");

    /* ---- 边界与错误 ---- */
    check(pte_bits_for(f(false, false, false, false)).error() == Map_err::Bad_flags,
          "三权限全无 → Bad_flags");
    check(pte_bits_for(f(false, true, false, false)).error() == Map_err::Bad_flags,
          "只写（W 而无 R）→ Bad_flags（RISC-V 不允许只写页）");
    check(pte_bits_for(f(true, false, true, false)).has_value(),
          "只读可执行（RX）合法 —— RISC-V 允许只执行页");

    /* ---- 窗口判据（ADR-0011 §1.2 的纯部分）---- */
    using kernel::vm::in_user_window;
    using kernel::vm::PLIC_PA;
    using kernel::vm::MMIO_BASE;
    using kernel::vm::DIRECT_BASE;
    check( in_user_window(0x1000), "0x1000 在用户窗口内");
    check( in_user_window(PLIC_PA), "PLIC 的**物理**地址数值上在窗口内（X12 的现象）");
    check(!in_user_window(MMIO_BASE), "但 MMIO 窗口**不在**用户窗口内 ⇒ 用户页装不进去");
    check(!in_user_window(DIRECT_BASE), "直映射窗口也不在");

    if (g_failures == 0) {
        std::printf("  ✓ V4（L1，纯核心）通过\n");
        return 0;
    }
    std::printf("  ✗ V4（L1，纯核心）失败：%d 项\n", g_failures);
    return 1;
}
