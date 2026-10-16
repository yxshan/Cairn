#include <kernel/lib/assert.hpp>
#include <kernel/vm/phys.hpp>

/**
 * @brief vm 的副作用外壳：帧池这个可变状态的所有者。
 *
 * @resp   持有整台机器的空闲帧位图，提供取帧、连续取帧、归还、计数这几件事；
 *         内核自己占用的区间在 init 时被保留，从此不再出现在分配结果里。
 * @nonresp 不决定"谁能用哪个帧"（能力归 cap），不建立映射（页表归 address_space），
 *         也不做任何 I/O 或加锁 —— v1 是单 hart，故不设锁。
 * @onfail 分配失败返回空 Optional（池耗尽是正常路径，不是错误）；
 *         归还时的编程错误（越界地址、未对齐）由 KASSERT 当场 panic，
 *         因为静默接受会让同一个帧被交给两个持有者。
 *
 * @note 可变状态的所有者（F1 / F4，参见 tools/gates.py）：下面那个内部链接的
 *       constinit 对象是唯一的持有者，外部只能经本文件的接口访问它 ——
 *       这正是 F4 说的"模块的可变状态必须是单一命名的所有者"（同上，参见 tools/gates.py）。
 * @note 池放在命名空间作用域而不是栈上，有两个理由：
 *       ① F4 的这条要求 —— 它就是"单一名所有者"的正例（参见 tools/gates.py）；
 *       ② -Wframe-larger-than=4096（S4.1，参见 Makefile）不允许整张位图
 *          （Frame_count/8 字节）出现在任何函数的栈帧里（M0-4 实测被它拒绝过）。
 */
namespace kernel::vm {

namespace {

/* 位 = 1 表示已用。init 之前全为 0（全空闲），由 init 保留内核区间。 */
constinit lib::Bitmap<Frame_count> g_used{};
constinit usize g_reserved = 0;

} // namespace

/**
 * @brief 初始化帧池：保留 [RAM_BASE, reserved_end)，其余帧视为空闲。
 *
 * @param[in] reserved_end 内核映像末尾的物理地址（含）。
 *
 * @pre 只能调用一次；且 reserved_end 必须落在 RAM 内（见下面的 KASSERT）。
 * @post 此后分配器不会返回内核占用区间里的任何帧。
 * @warning reserved_end 必须是物理地址（PA），不是链接器给的虚拟地址 ——
 *          传 VMA 会让钳位把整个池保留掉，于是 free=0 而没有任何报错。
 */
void init(Phys_addr reserved_end) noexcept
{
    /* 这一条是 M0-5 那次真 bug 的直接产物：reserved_end 若落在 RAM 之外
     * （例如误传了 VMA 而不是 PA），reserve_range 的钳位会把整个池保留掉，
     * 表现为 free=0 而毫无报错。宁可在这里立刻死，也不要静默地把内存管理废掉。 */
    KASSERT(reserved_end.raw <= RAM_BASE + RAM_SIZE);

    reserve_range(g_used, Phys_addr{ RAM_BASE }, reserved_end);
    /* 保留数当场从位图推出来（总帧数减空闲数），不另存一份计数 ——
     * 两份状态迟早会漂移，而位图是唯一真相。 */
    g_reserved = g_used.count_clear() == Frame_count ? 0 : (Frame_count - g_used.count_clear());
}

/**
 * @brief 取一个空闲帧。
 *
 * @return 成功时给出该帧的物理地址；池空时返回空的 Optional。
 *
 * @post 成功返回的帧不再空闲（再次取不会得到同一个）。
 * @note 返回的是物理地址而不是帧号：调用方（页表、ELF 装载）要的就是 PA，
 *       帧号只在池内部有意义。
 */
lib::Optional<Phys_addr> alloc_frame() noexcept
{
    const auto frame = g_used.take_first_clear();
    if (!frame.has_value()) { return lib::Optional<Phys_addr>{}; }
    return lib::Optional<Phys_addr>{ frame_to_pa(frame.value()) };
}

/**
 * @brief 取 n 个物理连续的空闲帧，返回最低那一帧的物理地址。
 *
 * @param[in] n 需要的帧数；n == 0 时返回空（没有"零帧"的地址可言）。
 * @return 成功时最低帧的物理地址（后续帧是它加整数倍页大小）；失败时空 Optional。
 *
 * @post 成功后 [返回地址, 返回地址 + n*PAGE_SIZE) 全部已标记为已用。
 * @note 为什么必须整段连续：内核 trap 栈要当栈用，而直映射里
 *       direct_kva(pa) = DIRECT_BASE + pa 是恒等的 —— 只有物理上连续的帧
 *       才拼得出一个按 VA 连续递减的栈；take_first_clear 逐帧取在有空洞时
 *       不保证连续，故不能拿它凑栈。
 */
lib::Optional<Phys_addr> alloc_frame_run(usize n) noexcept
{
    const auto first = g_used.take_run(n);
    if (!first.has_value()) { return lib::Optional<Phys_addr>{}; }
    return lib::Optional<Phys_addr>{ frame_to_pa(first.value()) };
}

/**
 * @brief 归还 alloc_frame_run 取出的一整段连续帧。
 *
 * @param[in] base 该段的起始物理地址（alloc_frame_run 的返回值）。
 * @param[in] n    帧数，必须与取的时候相同。
 *
 * @pre base 是取自 alloc_frame_run 的段首；传别的地址会归还到错误的帧上。
 * @post n 个帧重新变为空闲。
 * @note 逐帧归还而不是整段清位：位图的连续性检查省不掉，而这里 n 很小。
 */
void free_frame_run(Phys_addr base, usize n) noexcept
{
    for (usize i = 0; i < n; ++i) {
        free_frame(Phys_addr{ base.raw + i * PAGE_SIZE });
    }
}

/**
 * @brief 归还一个帧。
 *
 * @param[in] pa 该帧的物理地址，必须落在 RAM 内且页对齐。
 *
 * @pre pa 是当前真正被占用的一帧（见下面的已知局限）。
 * @post 该帧重新变为空闲。
 * @warning 越界或未对齐的 pa 是编程错误，KASSERT 直接 panic ——
 *          静默钳到别的帧上会让帧池悄悄损坏。
 */
void free_frame(Phys_addr pa) noexcept
{
    KASSERT(in_ram(pa));
    KASSERT(is_page_aligned(pa));
    g_used.clear(pa_to_frame(pa));
}

/* 三个计数：free 是分配器当下能给出去的帧数，total 是整个 RAM 的帧数，
 * reserved 是 init 保留给内核的那部分（供验收判据核对）。 */
usize frames_free() noexcept { return g_used.count_clear(); }
usize frames_total() noexcept { return Frame_count; }
usize frames_reserved() noexcept { return g_reserved; }

} // namespace kernel::vm
