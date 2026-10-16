/**
 * @brief L1（宿主）帧分配器测试：保留区、首次适配、归还复用、耗尽与已知局限。
 *
 * @resp    验证帧分配器在宿主编译下的行为：总帧数随内存大小走、保留区不可分配、
 *          连续分配地址递增且页对齐、归还后复用、取空后返回空。
 * @nonresp 不判定帧的归属（那是能力层的事），不测内核里的地址空间映射；
 *          不断言总帧数的具体数值（它随构建配置变化）。
 * @onfail  任何一条不成立时把失败计数加一并在退出码上体现，由构建脚本判定失败。
 *
 * @note 被测代码就是内核用的那一份（`src/vm/phys.cpp` + `src/vm/core_phys.cpp`），
 *       以宿主编译后直接驱动，不是另写一个等价实现。
 * @note `phys.cpp` 只有一处全局可变状态（单一命名的所有者，定义见 F4，参见之），
 *       宿主编译下同样成立，所以这份测试的结论可以直接外推到内核侧。
 * @note 本文件是 L1 层的验证手段：标准把它记为 `L1：分配器测试`
 *       （判据见 S6.4，参见之），与 V2 那一轮的验证记录同源（参见 V2）。
 * @see ADR-0021
 */

#include <kernel/vm/phys.hpp>

#include <cstdio>

namespace {

using kernel::lib::u64;
using kernel::lib::usize;
using kernel::vm::Phys_addr;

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

} // namespace

int main()
{
    using namespace kernel::vm;

    std::printf("L1 分配器测试（V2 的 L1 验证手段）\n");

    /* 保留前 2 MiB（= 512 帧）——与引导时「内核映像之前的 OpenSBI 段」同形。
     * 总帧数刻意不写死：它跟着构建期给定的 RAM_SIZE 走，
     * 写死会让「改内存大小」变成「到处找常数」，实测踩过这个坑。 */
    constexpr auto k_reserved = static_cast<kernel::lib::usize>(512);
    constexpr auto k_total    = kernel::vm::Frame_count;
    const Phys_addr reserved_end{ RAM_BASE + 2u * 1024 * 1024 };
    init(reserved_end);

    check(frames_total() == k_total, "总帧数 = Frame_count（= RAM_SIZE / 4 KiB）");
    check(frames_reserved() == k_reserved, "保留 512 帧（2 MiB）");
    check(frames_free() == k_total - k_reserved, "空闲 = 总数 - 保留");

    /* 首次分配应当从第一个空闲帧开始，即第 512 帧 = 0x8020_0000 */
    const auto f0 = alloc_frame();
    check(f0.has_value(), "能分配到帧");
    check(f0.has_value() && f0.value().raw == RAM_BASE + k_reserved * PAGE_SIZE,
          "首次分配落在第 512 帧（0x8020_0000），保留区不可分配");
    check(frames_free() == k_total - k_reserved - 1, "分配后空闲数减一");

    /* 连续分配：地址递增、互不相同、页对齐、都在 RAM 内。
     * 四个性质分开记：合成一个 bool 的话失败时看不出是哪一个坏了。 */
    bool sequential = true;
    bool aligned = true;
    bool in_range = true;
    Phys_addr prev = f0.value();
    for (usize i = 0; i < 100; ++i) {
        const auto f = alloc_frame();
        if (!f.has_value()) { sequential = false; break; }
        if (f.value().raw != prev.raw + PAGE_SIZE) { sequential = false; }
        if (!is_page_aligned(f.value())) { aligned = false; }
        if (!in_ram(f.value())) { in_range = false; }
        prev = f.value();
    }
    check(sequential, "连续分配地址逐个递增（首次适配）");
    check(aligned, "分配结果页对齐");
    check(in_range, "分配结果落在 RAM 内");

    /* 归还，计数恢复，再分配应复用刚归还的那一帧 */
    free_frame(prev);
    check(frames_free() == k_total - k_reserved - 101 + 1, "归还后空闲数加一");
    const auto reused = alloc_frame();
    check(reused.has_value() && reused.value().raw == prev.raw, "再次分配复用刚归还的帧");

    /* 耗尽：一路取空，计数必须归零，且此后返回空 */
    usize extra = 0;
    while (alloc_frame().has_value()) { ++extra; }
    check(frames_free() == 0, "取空后空闲数 = 0");
    check(!alloc_frame().has_value(), "池空时返回空（不是越界、不是保留帧）");
    check(extra == k_total - k_reserved - 101, "取空的帧数 = 空闲总数，既不多也不少");

    /* 全满时归还一帧即可再分配。
     *
     * 这条同时暴露了本层的已知局限：位图分不清「保留」与「已分配」，
     * 所以归还一个从未分配过的帧（含保留区的帧）无法被识别出来。
     * 归属判定在上层（`cap` 决定谁持有哪个帧），本层只判定位图；
     * 完整的说明见 phys.hpp 的「已知局限」。 */
    free_frame(Phys_addr{ RAM_BASE });
    check(frames_free() == 1, "归还保留区的帧也生效 —— 本层只判定位图，不判定归属（已知局限）");
    const auto again = alloc_frame();
    check(again.has_value() && again.value().raw == RAM_BASE, "归还后立即可再分配");

    if (g_failures == 0) {
        std::printf("  ✓ V2（L1）通过\n");
        return 0;
    }
    std::printf("  ✗ V2（L1）失败：%d 项\n", g_failures);
    return 1;
}
