/**
 * @brief L1（宿主）映射标志测试：把映射请求翻译成页表项位的判定。
 *
 * @resp    穷举 16 种权限标志组合，验证哪些合法、每种合法组合产出的页表项位
 *          与请求逐位一致，以及三种非法组合各自的判定；并检查地址窗口的边界。
 * @nonresp 不验证页表的遍历与安装（那需要真实内存，只能在端到端层验），
 *          不测地址空间的创建与销毁。
 * @onfail  任何一条不成立时把失败计数加一并在退出码上体现，由构建脚本判定失败。
 *
 * @note 这里验的是判定而不是遍历：判定是纯核心，可以穷举；遍历要靠端到端。
 * @note 穷举而不抽查，因为「哪些组合非法」这件事本身就是容易写错的规则。
 * @see ADR-0011 §1.2
 * @see ADR-0021
 */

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

/* 样本空间自校验：穷举的样本空间就是四个布尔位的 16 种组合。
 * 这一条同时护住「穷举」这个说法 —— 结构一变，样本空间就不再是 16 种。 */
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
                        /* 非法只允许两种成因：三种权限全无，或者「写而无读」。
                         * 其它任何组合被判非法都是实现错了。 */
                        const bool none = (r == 0 && w == 0 && x == 0);
                        const bool wonly = (w != 0 && r == 0);
                        if (!none && !wonly) { all_ok = false; }
                        if (res.error() != Map_err::Bad_flags) { all_ok = false; }
                        continue;
                    }
                    ++legal;
                    const u64 b = res.value();

                    /* 合法者必须是有效的叶：判定产出的是页表项位，不是标志结构体 */
                    if (!kernel::arch::pte_is_valid(b) || !kernel::arch::pte_is_leaf(b)) {
                        all_ok = false;
                    }
                    /* 权限位必须与请求逐位一致：多一位就是抬权，少一位就是功能丢失 */
                    if (kernel::arch::pte_is_user(b) != (u != 0)) { all_ok = false; }
                    if (((b & kernel::arch::PteRead) != 0) != (r != 0)) { all_ok = false; }
                    if (((b & kernel::arch::PteWrite) != 0) != (w != 0)) { all_ok = false; }
                    if (((b & kernel::arch::PteExecute) != 0) != (x != 0)) { all_ok = false; }
                    /* 全局位当且仅当非用户页：两者语义互斥，同时置位会让别名行为不可预期 */
                    if (((b & kernel::arch::PteGlobal) != 0) != (u == 0)) { all_ok = false; }
                    /* 访问位与脏位必须预先置起：v1 不处理页错误，缺了它们第一次访问就陷入 */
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
    // 用户页必须带用户位且不带全局位，两者是一对反义词。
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

    /* ---- 窗口判据（ADR-0011 §1.2 的纯部分，参见之）---- */
    using kernel::vm::in_user_window;
    using kernel::vm::PLIC_PA;
    using kernel::vm::MMIO_BASE;
    using kernel::vm::DIRECT_BASE;
    check( in_user_window(0x1000), "0x1000 在用户窗口内");
    // 中断控制器的物理地址在数值上恰好落进用户窗口：这正是当初那个坑的形状 ——
    // 判窗口不能只看数值，还要看它是不是被映射成了用户页。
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
