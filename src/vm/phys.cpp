#include <kernel/lib/assert.hpp>
#include <kernel/vm/phys.hpp>

/* vm 的副作用外壳：帧池这个**可变状态的所有者**（F1 / F4）。
 *
 * F4 要求"模块的可变状态必须是单一命名的所有者，且只能经该模块接口访问"。
 * 本文件正是它说的那个形式：一个内部链接的 `constinit` 对象 + 一组接口。
 *
 * 池放在**命名空间作用域**而不是栈上，有两个理由：
 *   ① F4 —— 它就是"单一名所有者"的正例；
 *   ② `-Wframe-larger-than=4096`（S4.1）**不允许**整张位图（`Frame_count/8` 字节）出现在
 *      任何函数的栈帧里（M0-4 实测被它拒绝过）。*/

namespace kernel::vm {

namespace {

/* 位 = 1 表示**已用**。`init` 之前全为 0（全空闲），由 `init` 保留内核区间。 */
constinit lib::Bitmap<Frame_count> g_used{};
constinit usize g_reserved = 0;

} // namespace

void init(Phys_addr reserved_end) noexcept
{
    /* 这一条是 M0-5 那次真 bug 的直接产物：`reserved_end` 若落在 RAM 之外
     * （例如误传了 VMA 而不是 PA），`reserve_range` 的钳位会把**整个池**保留掉，
     * 表现为 `free=0` 而毫无报错。宁可在这里立刻死，也不要静默地把内存管理废掉。 */
    KASSERT(reserved_end.raw <= RAM_BASE + RAM_SIZE);

    reserve_range(g_used, Phys_addr{ RAM_BASE }, reserved_end);
    g_reserved = g_used.count_clear() == Frame_count ? 0 : (Frame_count - g_used.count_clear());
}

lib::Optional<Phys_addr> alloc_frame() noexcept
{
    const auto frame = g_used.take_first_clear();
    if (!frame.has_value()) { return lib::Optional<Phys_addr>{}; }
    return lib::Optional<Phys_addr>{ frame_to_pa(frame.value()) };
}

lib::Optional<Phys_addr> alloc_frame_run(usize n) noexcept
{
    const auto first = g_used.take_run(n);
    if (!first.has_value()) { return lib::Optional<Phys_addr>{}; }
    return lib::Optional<Phys_addr>{ frame_to_pa(first.value()) };
}

void free_frame_run(Phys_addr base, usize n) noexcept
{
    for (usize i = 0; i < n; ++i) {
        free_frame(Phys_addr{ base.raw + i * PAGE_SIZE });
    }
}

void free_frame(Phys_addr pa) noexcept
{
    KASSERT(in_ram(pa));
    KASSERT(is_page_aligned(pa));
    g_used.clear(pa_to_frame(pa));
}

usize frames_free() noexcept { return g_used.count_clear(); }
usize frames_total() noexcept { return Frame_count; }
usize frames_reserved() noexcept { return g_reserved; }

} // namespace kernel::vm
