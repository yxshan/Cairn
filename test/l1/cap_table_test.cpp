/**
 * @brief L1（宿主）能力表测试：创建、派生（衰减）、运行期闸门、释放与代数。
 *
 * @resp    验证能力表这四件事的对外行为：成功的路径、被拒的路径、
 *          槽位记录的内容（权利与来源），以及表满与代数递增这两条边界。
 * @nonresp 不测权利运算本身（那一份在另一个测试里穷举），
 *          不测内核的运行期路径与并发。
 * @onfail  任何一条断言不成立时把失败计数加一并在退出码上体现，由构建脚本判定失败。
 *
 * @note 被测代码就是内核用的那一份（`src/cap/space.cpp` + `core_slot.cpp` +
 *       `core_rights.cpp`），不是副本。
 * @note 能力表是值类型，所以测试可以就地建一个全新的表，不必去动内核的那一份 ——
 *       这也意味着本测试不会污染引导期的状态。
 * @see ADR-0010
 * @see ADR-0021
 */

#include <kernel/cap/space.hpp>
#include <kernel/vm/frame.hpp>

#include <cstdio>

namespace {

using kernel::cap::Space;
using kernel::cap::Kind;
using kernel::cap::boot_space;
using kernel::lib::GAll;
using kernel::lib::Generic;
using kernel::lib::Slot_id;
using kernel::lib::only;
using kernel::vm::Frame;

int g_failures = 0;

void check(bool cond, const char* what) noexcept
{
    if (cond) { std::printf("  ✓ %s\n", what); }
    else      { std::printf("  ✗ %s\n", what); ++g_failures; }
}

constexpr kernel::lib::u64 k_pa = 0x8020'0000ull;

} // namespace

/* 不可伪造性的编译器强制部分：铸造令牌在能力模块之外不可构造。
 * 拿不到令牌就调不动 `T::CapFactory::make`，于是伪造不出能力对象。
 * 这一条只能写成 static_assert：伪造的代码根本编译不过。 */
static_assert(!__is_constructible(kernel::cap::Mint_token),
              "Mint_token 必须只有 cap::Space 能构造");

int main()
{
    std::printf("L1 能力表测试（V3：创建 / 派生 / 衰减 / 释放）\n");

    Space sp{};

    /* ---- 创建 ---- */
    const auto c = sp.create<Frame, GAll, Frame::full()>(k_pa);
    check(c.has_value(), "create：铸造成立");
    check(sp.live_count() == 1, "create：占用一个槽位");
    check(sp.resolve(c.value()).has_value(), "resolve：刚铸的能力可用");
    check(sp.resolve(c.value()).value() == k_pa, "resolve：取回的是同一个对象");

    /* ---- 派生（衰减）---- */
    const auto ro = sp.derive<Frame, GAll, Frame::full(), GAll,
                              Frame::only(Frame::R::Read)>(c.value());
    check(ro.has_value(), "derive：衰减派生成立");
    // 派生分配新槽位而不是造一个视图：否则释放语义会变成引用计数，两处都要管。
    check(sp.live_count() == 2, "derive：**分配了新槽位**（不是视图）");
    check(ro.value().id() != c.value().id(), "derive：新槽位的 id 与源不同");
    check(sp.resolve(ro.value()).has_value(), "resolve：派生出的能力可用");

    /* 来源槽位被记录（派生过的能力要能说清自己从哪来；依据见 05 §0「来源槽位须记」） */
    const auto slot = sp.peek(ro.value().id());
    check(slot.has_value() && slot.value().kind == Kind::Frame, "槽位的 kind = Frame");
    // 运行期授予是唯一真相：静态类型合法不代表槽位里真的给了这个权利。
    check(slot.has_value() && slot.value().rights == 1, "槽位里存的是**衰减后**的权利（唯一真相）");
    check(slot.has_value() && slot.value().src_index == c.value().id().index,
          "槽位记录了来源索引");

    /* ---- 运行期的收窄闸门 ----
     * 源槽位的授予只有 {Read}（把 full 衰减成 Read 后再派生）： */
    const auto narrow_src = sp.create<Frame, GAll, Frame::only(Frame::R::Read)>(k_pa);
    check(narrow_src.has_value(), "再铸一个只有 Read 的能力");
    /* 用一个类型上合法的能力去请求 Read：可用 */
    const auto ok = sp.derive<Frame, GAll, Frame::only(Frame::R::Read), GAll,
                              Frame::only(Frame::R::Read)>(narrow_src.value());
    check(ok.has_value(), "派生：请求的权利确实被覆盖 → 成立");

    /* 伪造场景故意不写在这里：要调 `Frame::CapFactory::make` 就得有铸造令牌，
     * 而它在能力模块之外不可构造（见文件顶部的 static_assert）——所以「伪造」这段代码
     * 根本编译不过。一个必须靠「编译失败」来验证的性质，只能这样断言，
     * 不能写成运行期分支（写出来编译器就报错，正如本测试的第一版）。 */
    (void)narrow_src;

    /* ---- 释放 ---- */
    const auto id = c.value().id();
    const auto before = sp.live_count();              // 不手数槽位：只看差值
    check(sp.release(id), "release：释放成立");
    check(sp.live_count() == before - 1, "release：live_count 恰好减一");
    check(!sp.release(id), "release：重复释放被拒");
    check(!sp.resolve(c.value()).has_value(), "resolve：已释放的能力不可用");

    /* ---- 代数：旧 id 不得复活 ---- */
    const auto again = sp.create<Frame, GAll, Frame::full()>(k_pa + 0x1000);
    check(again.has_value(), "释放后能再铸");
    check(again.value().id().index == id.index, "新能力**复用了刚释放的槽位**");
    check(again.value().id().gen != id.gen, "但代数已递增 ⇒ 旧 id 不会复活");
    check(!sp.resolve(c.value()).has_value(),
          "用**旧 Cap**（旧代数）resolve 仍然失败 —— 这就是代数存在的理由");

    /* ---- 表满 ---- */
    Space small{};
    int made = 0;
    for (;;) {
        const auto x = small.create<Frame, GAll, Frame::full()>(k_pa);
        if (!x.has_value()) { break; }
        ++made;
        // 上界兜底：实现若把「表满」判错，这个循环会一直转下去。
        if (made > 1000) { break; }
    }
    check(made == static_cast<int>(small.capacity()), "表满时 create 返回空，且恰好装下 capacity() 个");

    (void)boot_space;   // 内核那份空间在宿主侧不参与本测试

    if (g_failures == 0) {
        std::printf("  ✓ V3（L1）通过\n");
        return 0;
    }
    std::printf("  ✗ V3（L1）失败：%d 项\n", g_failures);
    return 1;
}
