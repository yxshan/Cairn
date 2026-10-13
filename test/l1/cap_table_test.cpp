/* L1（hosted）能力表测试 —— V3（创建 / 派生 / 衰减 / 释放）。
 *
 * 被测代码是内核用的那一份（`src/cap/space.cpp` + `core_slot.cpp` + `core_rights.cpp`）。
 * `Space` 是**值类型**，所以测试可以就地建一个全新的表，不必去动内核的那一份。*/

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

/* C4 的编译器强制部分：`Mint_token` 在 `cap` 之外**不可构造**。
 * 拿不到令牌 ⇒ 调不动 `T::CapFactory::make` ⇒ 伪造不出 `Cap`。 */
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
    check(sp.live_count() == 2, "derive：**分配了新槽位**（不是视图）");
    check(ro.value().id() != c.value().id(), "derive：新槽位的 id 与源不同");
    check(sp.resolve(ro.value()).has_value(), "resolve：派生出的能力可用");

    /* 来源槽位被记录（05 §0：来源槽位须记） */
    const auto slot = sp.peek(ro.value().id());
    check(slot.has_value() && slot.value().kind == Kind::Frame, "槽位的 kind = Frame");
    check(slot.has_value() && slot.value().rights == 1, "槽位里存的是**衰减后**的权利（唯一真相）");
    check(slot.has_value() && slot.value().src_index == c.value().id().index,
          "槽位记录了来源索引");

    /* ---- C3 的运行期闸门 ----
     * 源槽位的授予只有 {Read}（把 full 衰减成 Read 后再派生）： */
    const auto narrow_src = sp.create<Frame, GAll, Frame::only(Frame::R::Read)>(k_pa);
    check(narrow_src.has_value(), "再铸一个只有 Read 的能力");
    /* 用一个**类型上合法**的 Cap 去请求 Read：可用 */
    const auto ok = sp.derive<Frame, GAll, Frame::only(Frame::R::Read), GAll,
                              Frame::only(Frame::R::Read)>(narrow_src.value());
    check(ok.has_value(), "派生：请求的权利确实被覆盖 → 成立");

    /* 伪造场景**故意不写在这里**：要调 `Frame::CapFactory::make` 就得有 `Mint_token`，
     * 而它在 `cap` 之外不可构造（见文件顶部的 `static_assert`）——所以"伪造"这段代码
     * **根本编译不过**。一个必须靠"编译失败"来验证的性质，只能这样断言，
     * 不能写成运行期分支（写出来编译器就报错了，正如本测试的第一版）。 */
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
