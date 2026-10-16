/**
 * @brief L1（宿主）上的衰减断言：验证「派生不能放大权利」这条核心结论。
 *
 * @resp    用穷举证明衰减与交集这两条运算的不变式对全部掩码成立，
 *          并抽查 Frame 的四个权利与引导默认值的具体语义
 *          （引导默认值只含读与映射，不含写）。
 * @nonresp 不测内核的运行期路径（那是 L2 端到端判据的事），
 *          不测能力槽位的生命周期（那在 _table 那一份里）。
 * @onfail  任何一条断言不成立时把失败计数加一并在退出码上体现，
 *          由构建脚本判定失败；本文件不 panic、不终止进程。
 *
 * @note 本测试的立场：结论不是「举几个例子成立」，而是「对所有掩码都成立」。
 *       所以核心不变式用穷举验证（8 位掩码的全部 65536 组），不是抽查。
 * @note 被测代码就是内核用的那一份（`src/cap/core_rights.cpp` + `lib::Cap` +
 *       `vm::Frame`），不是副本 —— 因此这里的断言一旦失败，内核里的实现就真的是坏的。
 * @note 本文件是 L1 层的验证手段：标准把它记为 `L1：C3 衰减断言`（判据参见 S6.4），
 *       与 V3 那一轮的验证记录同源（参见 V3）。
 * @see ADR-0016
 * @see ADR-0021
 */

#include <kernel/cap/rights.hpp>
#include <kernel/lib/core_cap.hpp>
#include <kernel/vm/frame.hpp>

#include <cstdio>

namespace {

using kernel::cap::attenuate;
using kernel::cap::intersect;
using kernel::cap::rights_covered;
using kernel::lib::Generic;
using kernel::lib::GenericSet;
using kernel::vm::Frame;

int g_failures = 0;

void check(bool cond, const char* what) noexcept
{
    if (cond) {
        std::printf("  ✓ %s\n", what);
    } else {
        std::printf("  ✗ %s\n", what);
        ++g_failures;
    }
}

/* 穷举 8 位掩码的全部 (held, requested) 组合，验证衰减的核心不变式。
 * 这就是「衰减断言」该有的强度：不是举例，是全称。 */
bool exhaustive_attenuation() noexcept
{
    for (unsigned held = 0; held <= 0xFF; ++held) {
        for (unsigned req = 0; req <= 0xFF; ++req) {
            const auto h = static_cast<kernel::lib::u16>(held);
            const auto r = static_cast<kernel::lib::u16>(req);

            // 每一条都单独判：合起来写会让失败原因不可辨。
            /* ① 派生结果永远被源覆盖 */
            if (!rights_covered(attenuate(h, r), h)) { return false; }
            /* ② 派生结果永远被请求覆盖 */
            if (!rights_covered(attenuate(h, r), r)) { return false; }
            /* ③ 派生结果不多于源与请求各自的位 —— ②③ 是位级的复核 */
            if ((attenuate(h, r) & ~h) != 0) { return false; }
            if ((attenuate(h, r) & ~r) != 0) { return false; }
            /* ④ 幂等：再衰减一次不变 */
            if (attenuate(attenuate(h, r), r) != attenuate(h, r)) { return false; }
            /* ⑤ 交集同样有界且对称 */
            if (!rights_covered(intersect(h, r), h)) { return false; }
            if (intersect(h, r) != intersect(r, h)) { return false; }
            /* ⑥ 覆盖关系的自反与传递 */
            if (!rights_covered(h, h)) { return false; }
            if (rights_covered(h, r) && rights_covered(r, 0) && h != 0) { return false; }
        }
    }
    return true;
}

/* 通用权利层（两个位）也穷举：位少不等于可以抽查，
 * 因为这里要证明的是「派生不放大」这条结论在通用层同样成立。 */
bool exhaustive_generic() noexcept
{
    for (unsigned held = 0; held <= 3; ++held) {
        for (unsigned req = 0; req <= 3; ++req) {
            const auto h = static_cast<kernel::lib::u8>(held);
            const auto r = static_cast<kernel::lib::u8>(req);
            const auto d = kernel::lib::intersect(GenericSet{ h }, GenericSet{ r });
            // 两种写法都查：位运算的面貌与子集判定的面貌必须一致。
            if ((d.mask & static_cast<kernel::lib::u8>(~h)) != 0) { return false; }
            if (!kernel::lib::is_subset_of(d, GenericSet{ h })) { return false; }
        }
    }
    return true;
}

} // namespace

int main()
{
    std::printf("L1 C3 衰减断言（V3 的 L1 验证手段）\n");

    check(exhaustive_attenuation(), "穷举 8 位掩码全部 65536 组：C3 核心不变式成立");
    check(exhaustive_generic(), "穷举通用权利层全部 16 组：派生不放大");

    /* 具体语义：Frame 的四个权利 */
    check(Frame::permits(Frame::full(), Frame::R::Map), "full() 含 Map");
    check(!Frame::permits(Frame::only(Frame::R::Read), Frame::R::Write),
          "only(Read) 不含 Write");

    /* 引导默认值：{Read, Map}，不含 Write（定义见 ADR-0016 §1.2，参见之）。
     * 这一条是「最小授权」的落地检查 —— 默认值一旦含 Write，所有进程开局就能写帧。 */
    check(Frame::boot_default().mask == 9, "Frame 引导默认值 = {Read, Map} = 0x9");
    check(!Frame::permits(Frame::boot_default(), Frame::R::Write),
          "引导默认值不含 Write（最小授权：要写帧须显式衰减出 Write）");

    /* 从引导默认值再衰减：只能变小 */
    const auto narrowed = Frame::intersect(Frame::boot_default(), Frame::only(Frame::R::Read));
    check(narrowed.mask == 1, "从 boot_default 再衰减到 {Read} 成立");
    check(!Frame::permits(narrowed, Frame::R::Map), "衰减后 Map 确实没了");
    check(rights_covered(narrowed.mask, Frame::boot_default().mask),
          "衰减结果被源覆盖（C3）");
    check(!rights_covered(Frame::boot_default().mask, narrowed.mask),
          "反过来不成立 —— 放大是不可能的");

    /* 通用层：Duplicate 与 Transfer 是独立的两个位。
     * 这两个位必须分开，否则继承与跨主体传递就用同一个开关，
     * 而它们的授权要求本来就不同。 */
    check(kernel::lib::permits(kernel::lib::only(Generic::Duplicate), Generic::Duplicate),
          "Duplicate 位独立");
    check(!kernel::lib::permits(kernel::lib::only(Generic::Duplicate), Generic::Transfer),
          "持有 Duplicate 不等于持有 Transfer（ADR-0012 的继承闸门依赖这一点）");
    check(kernel::lib::permits(kernel::lib::GAll, Generic::Transfer), "GAll 含 Transfer");

    if (g_failures == 0) {
        std::printf("  ✓ V3（L1，C3 部分）通过\n");
        return 0;
    }
    std::printf("  ✗ V3（L1，C3 部分）失败：%d 项\n", g_failures);
    return 1;
}
