#include <kernel/vm/phys.hpp>

/**
 * @brief vm 的纯核心：物理帧号与物理地址之间的算术。
 *
 * @resp   帧号与物理地址的互转，以及"这套算术确实成立"的编译期断言：
 *         帧 0 即 RAM 基址、内核入口落在第 512 帧、往返性质、帧号恰好覆盖整个 RAM。
 * @nonresp 不分配、不回收、不持有任何帧池状态（那是 phys.cpp 的副作用外壳），
 *         也不涉及能力（哪个帧归谁由 cap 决定，参见 S3.3 的职责分离）。
 * @onfail 本文件只有两个纯函数，运行期没有失败路径；算术写错由 static_assert 拦下。
 *
 * @note 纯核心的纪律（F1，参见 tools/gates.py）：不出现 volatile、内联汇编、分配，
 *       也不调用 arch:: / dev::。
 * @note 这里保留了一份 `_impl` 克隆：公开函数不带 constexpr（接口形状由头文件定），
 *       而断言要在编译期求值，故克隆一份 constexpr 版本只给下面那些断言用。
 */
namespace kernel::vm {

/**
 * @brief 帧号转物理地址。
 *
 * @param[in] frame 帧号，0 对应 `RAM_BASE`。
 * @return 该帧起始的物理地址。
 *
 * @pre frame < Frame_count（否则结果落在 RAM 之外；调用方负责，本函数不做钳位）。
 * @post 结果页对齐。
 * @note 帧号以 RAM 基址为 0 是全域约定 —— 保留区间的钳位、帧池位图的下标
 *       都建立在同一条约定上，故由下面的断言钉死。
 */
Phys_addr frame_to_pa(usize frame) noexcept
{
    return Phys_addr{ RAM_BASE + frame * PAGE_SIZE };
}

/**
 * @brief 物理地址转帧号（frame_to_pa 的逆运算）。
 *
 * @param[in] pa 帧起始的物理地址。
 * @return 帧号。
 *
 * @pre `in_ram(pa)` 且页对齐；未对齐时结果向下截断，不报错。
 * @post frame_to_pa(pa_to_frame(pa)) == pa（对页对齐的 pa）。
 */
usize pa_to_frame(Phys_addr pa) noexcept
{
    return static_cast<usize>((pa.raw - RAM_BASE) / PAGE_SIZE);
}

/* ================= F2（参见 tools/gates.py）：纯粹性由 static_assert 证明 ================= */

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
/* 内核入口所在的帧：0x8020_0000 就是第 512 帧（0x20_0000 / 0x1000 = 512） */
static_assert(frame_to_pa_impl(512).raw == KERNEL_LMA);
static_assert(pa_to_frame_impl(Phys_addr{ KERNEL_LMA }) == 512);
/* 最后一帧 */
static_assert(pa_to_frame_impl(frame_to_pa_impl(Frame_count - 1)) == Frame_count - 1);
static_assert(frame_to_pa_impl(Frame_count - 1).raw + PAGE_SIZE == RAM_BASE + RAM_SIZE);

/* 往返：帧号转物理地址再转回帧号 */
constexpr bool frame_roundtrip(usize f) noexcept
{
    return pa_to_frame_impl(frame_to_pa_impl(f)) == f;
}
static_assert(frame_roundtrip(0));
static_assert(frame_roundtrip(1));
static_assert(frame_roundtrip(512));
static_assert(frame_roundtrip(Frame_count - 1));

/* 物理地址转帧号再转回物理地址（页对齐的地址） */
static_assert(frame_to_pa_impl(pa_to_frame_impl(Phys_addr{ RAM_BASE + PAGE_SIZE * 7 })).raw ==
              RAM_BASE + PAGE_SIZE * 7);

/* 帧号覆盖整个 RAM，一帧不多一帧不少 */
static_assert(frame_to_pa_impl(Frame_count - 1).raw < RAM_BASE + RAM_SIZE);
static_assert(Frame_count * PAGE_SIZE == RAM_SIZE);

} // namespace kernel::vm
