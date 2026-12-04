#ifndef KERNEL_VM_PHYS_HPP
#define KERNEL_VM_PHYS_HPP

/**
 * @brief vm：物理页帧的分配与回收（参见 V2）。
 *
 * @resp    帧号与物理地址的互换、页对齐与"是否在 RAM 内"的判据、保留区间的标记，
 *          以及帧池的分配、归还与计数。
 * @nonresp 不涉及能力：本文件只回答"哪个物理帧空闲"，"谁能用它"由 `cap` 决定
 *          （职责分离参见 S3.3）。`Cap<Frame>` 是能力表的题目（参见 V3）。
 * @onfail  池空返回空 Optional；归还时若帧不合法（不在 RAM 内或未页对齐）则 `panic`
 *          —— 那是编程错误，不是可预期失败。
 *
 * @note 分工：纯核心是帧号与物理地址的算术、保留区间的标记规则（`core_phys.cpp`
 *       与本头文件的模板 `reserve_range`）；副作用外壳是帧池这个可变状态的所有者
 *       （`phys.cpp`，单一命名所有者加 `constinit`，参见 F1 与 F4）。
 * @note 为什么帧号不引入强类型：它就是"以 `RAM_BASE` 为 0 的帧索引"，多一个类型只会
 *       在与字节数互转的地方添噪声；本接口用命名承担可读性（`frame_to_pa` /
 *       `pa_to_frame`）。
 */

#include <kernel/lib/core_bitmap.hpp>
#include <kernel/lib/core_optional.hpp>
#include <kernel/lib/types.hpp>
#include <kernel/vm/addr.hpp>

namespace kernel::vm {

using lib::usize;   // 帧号与计数用 usize；`lib::` 前缀在这个文件里只是噪声

/** @brief 物理地址的薄包装（默认成员初始化器是必需的，参见 F14）。 */
struct Phys_addr {
    lib::u64 raw = 0;
};

inline constexpr usize Frame_size  = PAGE_SIZE;
inline constexpr usize Frame_count = RAM_SIZE / PAGE_SIZE;   // 由 RAM_SIZE 推导

/// @brief 向下取整到页边界（落到本页的开头）。
[[nodiscard]] constexpr lib::u64 align_down_page(lib::u64 addr) noexcept
{
    return addr & ~(PAGE_SIZE - 1);
}

/// @brief 向上取整到页边界（已对齐时原样返回，不会多加一页）。
[[nodiscard]] constexpr lib::u64 align_up_page(lib::u64 addr) noexcept
{
    return (addr + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
}

/// @brief `align_up_page` 能接受的最大值；超过它 `addr + PAGE_SIZE - 1` 会回绕。
/// @note 为什么需要它：`align_up_page` 内部先加一页减一，接近上界时结果回绕成 0，
///       于是"算出来的长度是 0"与"长度本来就小"分不开。所有把用户给的长度
///       直接丢给对齐的地方，都要先用这个上界挡一次。
[[nodiscard]] constexpr lib::u64 max_alignable_len() noexcept
{
    return ~lib::u64{ 0 } - (PAGE_SIZE - 1);
}

/// @brief 该物理地址是否落在 RAM 窗口内（区间是左闭右开）。
[[nodiscard]] constexpr bool in_ram(Phys_addr pa) noexcept
{
    return pa.raw >= RAM_BASE && pa.raw < RAM_BASE + RAM_SIZE;
}

/// @brief 该物理地址是否是帧的起始地址（页对齐）。
[[nodiscard]] constexpr bool is_page_aligned(Phys_addr pa) noexcept
{
    return (pa.raw & (PAGE_SIZE - 1)) == 0;
}

//  帧号与物理地址互转。`pa_to_frame` 的前置条件是 `in_ram(pa)`：
// 越界输入不会报错，只会算出一个池子之外的帧号。
[[nodiscard]] Phys_addr frame_to_pa(usize frame) noexcept;
[[nodiscard]] usize pa_to_frame(Phys_addr pa) noexcept;

/** @brief 把 [begin, end) 覆盖到的整帧标记为已用。
 *
 * 半帧的边界向保留更多的方向取整（`align_down(begin)` / `align_up(end)`）——
 * 这是安全方向：宁可多留一个帧，不可把内核正在用的半帧分出去。 */
template <usize N>
constexpr void reserve_range(lib::Bitmap<N>& pool, Phys_addr begin, Phys_addr end) noexcept
{
    if (end.raw <= begin.raw) { return; }

    const usize first = static_cast<usize>((align_down_page(begin.raw) - RAM_BASE) / PAGE_SIZE);
    const usize last  = static_cast<usize>((align_up_page(end.raw) - RAM_BASE) / PAGE_SIZE);

    for (usize i = first; i < last && i < N; ++i) { pool.set(i); }
}

/* ============ 纯粹性证明（参见 F2）============ */

//  帧数跟着 RAM_SIZE 走，不是写死的常数 —— 内存大小由构建系统给
// （128 MiB 得到 32768 帧，512 MiB 得到 131072 帧）。写死会让改内存大小变成一个
// 必须到处找常数的活。
static_assert(Frame_count == RAM_SIZE / PAGE_SIZE);
static_assert(align_up_page(0) == 0);
static_assert(align_up_page(1) == PAGE_SIZE);
static_assert(align_up_page(PAGE_SIZE) == PAGE_SIZE);
static_assert(align_down_page(PAGE_SIZE + 1) == PAGE_SIZE);
static_assert(in_ram(Phys_addr{ RAM_BASE }));
static_assert(!in_ram(Phys_addr{ RAM_BASE - 1 }));
static_assert(!in_ram(Phys_addr{ RAM_BASE + RAM_SIZE }));

/** @brief 保留区间：半帧边界必须向"保留更多"取整 */
constexpr bool reserve_rounds_outward() noexcept
{
    lib::Bitmap<8> pool{};
    reserve_range(pool, Phys_addr{ RAM_BASE + 1 }, Phys_addr{ RAM_BASE + PAGE_SIZE + 1 });
    /* 覆盖到第 0 与第 1 帧（begin 向下、end 向上） */
    return pool.test(0) && pool.test(1) && !pool.test(2);
}
static_assert(reserve_rounds_outward());

/** @brief 空区间或反序区间：不动任何位 */
constexpr bool reserve_empty_is_noop() noexcept
{
    lib::Bitmap<8> pool{};
    reserve_range(pool, Phys_addr{ RAM_BASE + PAGE_SIZE }, Phys_addr{ RAM_BASE + PAGE_SIZE });
    reserve_range(pool, Phys_addr{ RAM_BASE + PAGE_SIZE * 2 }, Phys_addr{ RAM_BASE });
    return pool.count_clear() == 8;
}
static_assert(reserve_empty_is_noop());

/** @brief 区间超出池容量时不得越界写 */
constexpr bool reserve_clamps_to_pool() noexcept
{
    lib::Bitmap<4> pool{};
    reserve_range(pool, Phys_addr{ RAM_BASE }, Phys_addr{ RAM_BASE + PAGE_SIZE * 999 });
    return pool.full();
}
static_assert(reserve_clamps_to_pool());

/* ---- 副作用外壳（`phys.cpp`）---- */

//  初始化：保留 [RAM_BASE, reserved_end)，其余帧空闲。
// 只调用一次 —— 第二次调用会把已经分配出去的帧重新标成空闲。
void init(Phys_addr reserved_end) noexcept;

/** @brief 取一个空闲帧；池空时返回空 Optional。 */
[[nodiscard]] lib::Optional<Phys_addr> alloc_frame() noexcept;

/** @brief 取 `n` 个物理连续的空闲帧，返回最低那一帧的物理地址；找不到返回空。
 *
 * 为什么需要它：内核 trap 栈必须是连续的物理帧 —— 入口把 `sp` 设成"栈顶"之后，
 * 所有压栈都按虚拟地址连续递减，而直映射是恒等的（`direct_kva(pa) = DIRECT_BASE + pa`），
 * 所以只有连续的帧才拼得成一个可用的栈。
 * `alloc_frame()` 逐帧取在有空洞时不保证连续性，故不能拿它凑栈。 */
[[nodiscard]] lib::Optional<Phys_addr> alloc_frame_run(usize n) noexcept;

/* 归还一个由 `alloc_frame_run` 取出的连续段（长度必须与取的时候一致）。 */
void free_frame_run(Phys_addr base, usize n) noexcept;

/**
 * @brief 归还一帧。
 * @param[in] pa 要归还的帧起始地址。
 * @pre   `in_ram(pa)` 且页对齐；不满足时 `panic`（编程错误，不是可预期失败）。
 * @post 该帧重新变为空闲。
 *
 * @warning 已知局限（记录在案，参见 V2）：帧池只有一张位图，因此它分不清"保留给内核"
 *          与"已分配给某人"。于是本函数识别不出：归还一个从未分配过的帧；
 *          同一帧归还两次（重复释放）。两者都会静默地让同一个帧被交给两个持有者。
 * @note 归属判定在上层（`cap` 决定谁持有哪个帧），所以 v1 靠调用方纪律保证。
 *       显而易见的修法是第二张"保留"位图（多 4 KiB），列为待定项；触发条件是
 *       "帧的释放时机可能被用户态影响"的路径出现。
 */
void free_frame(Phys_addr pa) noexcept;

/// @brief 当前空闲帧数。
[[nodiscard]] usize frames_free() noexcept;
/// @brief 帧池总帧数（由 `RAM_SIZE` 推导，不是常数）。
[[nodiscard]] usize frames_total() noexcept;
/// @brief 保留（不可分配）的帧数：含内核映像与保留区间。
[[nodiscard]] usize frames_reserved() noexcept;

} // namespace kernel::vm

#endif
