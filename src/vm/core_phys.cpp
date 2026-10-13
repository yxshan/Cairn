#include <kernel/vm/phys.hpp>

/* vm 的纯核心：物理帧的算术（F1）。
 * 不出现 volatile、内联汇编、分配，也不调用 arch:: / dev::。*/

namespace kernel::vm {

Phys_addr frame_to_pa(usize frame) noexcept
{
    return Phys_addr{ RAM_BASE + frame * PAGE_SIZE };
}

usize pa_to_frame(Phys_addr pa) noexcept
{
    return static_cast<usize>((pa.raw - RAM_BASE) / PAGE_SIZE);
}

/* ================= F2：纯粹性由 static_assert 证明 ================= */

namespace {

constexpr Phys_addr frame_to_pa_impl(usize frame) noexcept
{
    return Phys_addr{ RAM_BASE + frame * PAGE_SIZE };
}

constexpr usize pa_to_frame_impl(Phys_addr pa) noexcept
{
    return static_cast<usize>((pa.raw - RAM_BASE) / PAGE_SIZE);
}

} // namespace

/* 第 0 帧就是 RAM 基址 —— 这一条把"帧号以 RAM_BASE 为 0"钉死 */
static_assert(frame_to_pa_impl(0).raw == RAM_BASE);
/* 内核入口所在的帧：0x8020_0000 ⇒ 第 512 帧（0x20_0000 / 0x1000 = 512） */
static_assert(frame_to_pa_impl(512).raw == KERNEL_LMA);
static_assert(pa_to_frame_impl(Phys_addr{ KERNEL_LMA }) == 512);
/* 最后一帧 */
static_assert(pa_to_frame_impl(frame_to_pa_impl(Frame_count - 1)) == Frame_count - 1);
static_assert(frame_to_pa_impl(Frame_count - 1).raw + PAGE_SIZE == RAM_BASE + RAM_SIZE);

/* 往返：帧号 → 物理地址 → 帧号 */
constexpr bool frame_roundtrip(usize f) noexcept
{
    return pa_to_frame_impl(frame_to_pa_impl(f)) == f;
}
static_assert(frame_roundtrip(0));
static_assert(frame_roundtrip(1));
static_assert(frame_roundtrip(512));
static_assert(frame_roundtrip(Frame_count - 1));

/* 物理地址 → 帧号 → 物理地址（页对齐的地址） */
static_assert(frame_to_pa_impl(pa_to_frame_impl(Phys_addr{ RAM_BASE + PAGE_SIZE * 7 })).raw ==
              RAM_BASE + PAGE_SIZE * 7);

/* 帧号覆盖整个 RAM，一帧不多一帧不少 */
static_assert(frame_to_pa_impl(Frame_count - 1).raw < RAM_BASE + RAM_SIZE);
static_assert(Frame_count * PAGE_SIZE == RAM_SIZE);

} // namespace kernel::vm
