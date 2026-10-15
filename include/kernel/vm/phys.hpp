#ifndef KERNEL_VM_PHYS_HPP
#define KERNEL_VM_PHYS_HPP

/* vm：物理页帧的分配与回收（V2）。
 *
 * 分工（F1）：
 *   **纯核心** —— 帧号↔物理地址的算术、保留区间的标记规则（`core_phys.cpp` 与
 *   本头文件的模板 `reserve_range`）。
 *   **副作用外壳** —— 帧池这个可变状态的所有者（`phys.cpp`，F4 的 `constinit` 单一名所有者）。
 *
 * 为什么帧号不引入强类型：
 *   它就是"以 `RAM_BASE` 为 0 的帧索引"。多一个类型只会在与字节数互转处添噪声；
 *   本接口用**命名**承担可读性（`frame_to_pa` / `pa_to_frame`）。
 *
 * ⚠️ 与 `cap` 的边界：本文件**不涉及能力**。`Cap<Frame>` 是 V3（能力表）的题目——
 *    `vm` 只负责"哪个物理帧空闲"，"谁能用它"由 `cap` 决定（S3.3 的职责分离）。*/

#include <kernel/lib/core_bitmap.hpp>
#include <kernel/lib/core_optional.hpp>
#include <kernel/lib/types.hpp>
#include <kernel/vm/addr.hpp>

namespace kernel::vm {

using lib::usize;   // 帧号与计数用 usize；`lib::` 前缀在这个文件里只是噪声

/* 物理地址的薄包装。F14（默认成员初始化器）⇒ 可默认构造。 */
struct Phys_addr {
    lib::u64 raw = 0;
};

inline constexpr usize Frame_size  = PAGE_SIZE;
inline constexpr usize Frame_count = RAM_SIZE / PAGE_SIZE;   // 由 RAM_SIZE 推导

[[nodiscard]] constexpr lib::u64 align_down_page(lib::u64 addr) noexcept
{
    return addr & ~(PAGE_SIZE - 1);
}

[[nodiscard]] constexpr lib::u64 align_up_page(lib::u64 addr) noexcept
{
    return (addr + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
}

[[nodiscard]] constexpr bool in_ram(Phys_addr pa) noexcept
{
    return pa.raw >= RAM_BASE && pa.raw < RAM_BASE + RAM_SIZE;
}

[[nodiscard]] constexpr bool is_page_aligned(Phys_addr pa) noexcept
{
    return (pa.raw & (PAGE_SIZE - 1)) == 0;
}

/* 帧号 ↔ 物理地址。`pa_to_frame` 的前置条件是 `in_ram(pa)`。 */
[[nodiscard]] Phys_addr frame_to_pa(usize frame) noexcept;
[[nodiscard]] usize pa_to_frame(Phys_addr pa) noexcept;

/* 把 [begin, end) 覆盖到的**整帧**标记为已用。
 *
 * 半帧的边界向**保留更多**的方向取整（`align_down(begin)` / `align_up(end)`）——
 * 这是安全方向：宁可多留一个帧，不可把内核正在用的半帧分出去。 */
template <usize N>
constexpr void reserve_range(lib::Bitmap<N>& pool, Phys_addr begin, Phys_addr end) noexcept
{
    if (end.raw <= begin.raw) { return; }

    const usize first = static_cast<usize>((align_down_page(begin.raw) - RAM_BASE) / PAGE_SIZE);
    const usize last  = static_cast<usize>((align_up_page(end.raw) - RAM_BASE) / PAGE_SIZE);

    for (usize i = first; i < last && i < N; ++i) { pool.set(i); }
}

/* ================= F2：纯粹性由 static_assert 证明 ================= */

/* 帧数**跟着 RAM_SIZE 走**，不是写死的常数 —— 内存大小由构建系统给
 * （128 MiB ⇒ 32768，512 MiB ⇒ 131072）。写死会让改内存大小变成一个
 * 必须到处找常数的活。 */
static_assert(Frame_count == RAM_SIZE / PAGE_SIZE);
static_assert(align_up_page(0) == 0);
static_assert(align_up_page(1) == PAGE_SIZE);
static_assert(align_up_page(PAGE_SIZE) == PAGE_SIZE);
static_assert(align_down_page(PAGE_SIZE + 1) == PAGE_SIZE);
static_assert(in_ram(Phys_addr{ RAM_BASE }));
static_assert(!in_ram(Phys_addr{ RAM_BASE - 1 }));
static_assert(!in_ram(Phys_addr{ RAM_BASE + RAM_SIZE }));

/* 保留区间：半帧边界必须向"保留更多"取整 */
constexpr bool reserve_rounds_outward() noexcept
{
    lib::Bitmap<8> pool{};
    reserve_range(pool, Phys_addr{ RAM_BASE + 1 }, Phys_addr{ RAM_BASE + PAGE_SIZE + 1 });
    /* 覆盖到第 0 与第 1 帧（begin 向下、end 向上） */
    return pool.test(0) && pool.test(1) && !pool.test(2);
}
static_assert(reserve_rounds_outward());

/* 空区间或反序区间：不动任何位 */
constexpr bool reserve_empty_is_noop() noexcept
{
    lib::Bitmap<8> pool{};
    reserve_range(pool, Phys_addr{ RAM_BASE + PAGE_SIZE }, Phys_addr{ RAM_BASE + PAGE_SIZE });
    reserve_range(pool, Phys_addr{ RAM_BASE + PAGE_SIZE * 2 }, Phys_addr{ RAM_BASE });
    return pool.count_clear() == 8;
}
static_assert(reserve_empty_is_noop());

/* 区间超出池容量时不得越界写 */
constexpr bool reserve_clamps_to_pool() noexcept
{
    lib::Bitmap<4> pool{};
    reserve_range(pool, Phys_addr{ RAM_BASE }, Phys_addr{ RAM_BASE + PAGE_SIZE * 999 });
    return pool.full();
}
static_assert(reserve_clamps_to_pool());

/* ---- 副作用外壳（`phys.cpp`）---- */

/* 初始化：保留 [RAM_BASE, reserved_end)，其余帧空闲。只调用一次。 */
void init(Phys_addr reserved_end) noexcept;

/* 取一个空闲帧。池空时返回空。 */
[[nodiscard]] lib::Optional<Phys_addr> alloc_frame() noexcept;

/* 取 **n 个物理连续**的空闲帧，返回**最低**那一帧的物理地址；找不到返回空。
 *
 * 为什么需要它：内核 trap 栈必须是**连续**的物理帧 —— 入口把 `sp` 设成"栈顶"之后，
 * 所有压栈都按 VA 连续递减，而直映射是恒等的（`direct_kva(pa) = DIRECT_BASE + pa`），
 * 所以只有连续的帧才拼得成一个可用的栈。
 * `alloc_frame()` 逐帧取在有空洞时**不保证**连续性，故不能拿它凑栈。 */
[[nodiscard]] lib::Optional<Phys_addr> alloc_frame_run(usize n) noexcept;

/* 归还一个由 `alloc_frame_run` 取出的连续段。 */
void free_frame_run(Phys_addr base, usize n) noexcept;

/* 归还一帧。前置条件：`in_ram(pa)` 且页对齐（否则是编程错误 → `panic`）。
 *
 * ⚠️ **已知局限（V2 记录在案）**：帧池只有**一张**位图，因此它分不清
 *    "保留给内核" 与 "已分配给某人"。于是本函数**识别不出**：
 *      · 归还一个从未分配过的帧
 *      · 同一帧归还两次（double free）
 *    两者都会静默地让同一个帧被交给两个持有者。
 *
 *    归属判定在上层（`cap` 决定谁持有哪个帧），故 v1 由调用方纪律保证。
 *    **显而易见的修法是第二张"保留"位图**（+4 KiB）—— 列为待定项；
 *    触发条件：一旦出现"帧的释放时机可能被用户态影响"的路径。 */
void free_frame(Phys_addr pa) noexcept;

[[nodiscard]] usize frames_free() noexcept;
[[nodiscard]] usize frames_total() noexcept;
[[nodiscard]] usize frames_reserved() noexcept;

} // namespace kernel::vm

#endif
