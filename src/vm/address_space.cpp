#include <kernel/arch/csr.hpp>        // sfence.vma 的时机由 vm 决定、由 arch 执行（参见 ADR-0015 §1.6）
#include <kernel/arch/riscv64/pte.hpp>
#include <kernel/arch/layout.hpp>
#include <kernel/vm/address_space.hpp>
#include <kernel/vm/core_vaddr.hpp>

/**
 * @brief vm 的副作用外壳：页表遍历、建立/解除映射、当前用户地址空间的持有者。
 *
 * @resp   三件事：给出映射（map/unmap/protect 与 brk/mmap/munmap 的机制）、
 *         创建地址空间（含把内核半边克隆过来）、以及持有"当前用户地址空间"
 *         这个可变状态（组合根进用户态前装、离开时卸）。
 * @nonresp 不解析 ELF（那是 load_elf），不判权限（能力归 cap），
 *         不校验用户指针的数值合法性之外的东西（那是 syscall 的入口校验，
 *         本模块只提供 user_ok 这一条判据）；页表内存的读写归 arch。
 * @onfail 一切失败都翻成 Map_err 返回，不 panic；失败时保证不留半成品
 *         （brk/mmap 逐页分配失败会回滚，见 rollback）。
 *
 * @note 页表遍历与安装是副作用外壳（F1，参见 tools/gates.py）：纯核心
 *       （core_map.cpp 的标志翻译、core_vaddr.cpp 的地址算术）在这里被使用，
 *       而帧分配、PTE 写入、sfence.vma 这些效果集中在本文。
 */
namespace kernel::vm {

namespace {

//  向下走一级：返回下一级页表的物理地址；该级不存在则新建一个。
// （v1 不创建也不接受大页 —— 撞上大页时报 Huge_page 而不是悄悄覆盖。）
lib::Result<lib::u64, Map_err> descend(lib::u64 table_pa, lib::usize idx) noexcept
{
    const lib::u64 entry = arch::pte_load(table_pa, idx);

    if (arch::pte_is_valid(entry)) {
        //  有效且是叶：这一级本该是中间表，说明 va 落在大页覆盖的区间里。
        // 覆盖它等于悄悄吃掉一整片映射，所以宁可不支持。
        if (arch::pte_is_leaf(entry)) {
            return lib::Result<lib::u64, Map_err>{ lib::unexpected(Map_err::Huge_page) };
        }
        return lib::Result<lib::u64, Map_err>{ arch::pte_pa(entry) };
    }

    //  空的表项：新建一张表再挂上去。先清零是硬要求 —— 页表帧是复用来的，
    // 不清零就等于把上一个使用者的随机位当成合法的 PTE 用。
    const auto frame = alloc_frame();
    if (!frame.has_value()) {
        return lib::Result<lib::u64, Map_err>{ lib::unexpected(Map_err::No_frame) };
    }
    arch::pte_table_zero(frame.value().raw);
    arch::pte_store(table_pa, idx, arch::make_table_pte(frame.value().raw));
    return lib::Result<lib::u64, Map_err>{ frame.value().raw };
}

/* 走到该 va 的叶所在的那张表；任一级不存在则返回 false（不分配）。 */
bool walk_to_leaf_table(Address_space const& as, lib::u64 va, lib::u64& out_table,
                        lib::usize& out_index) noexcept
{
    if (as.root.raw == 0) { return false; }
    const auto v = decompose(va);

    const lib::u64 l1 = arch::pte_load(as.root.raw, v.vpn2);
    if (!arch::pte_is_valid(l1) || arch::pte_is_leaf(l1)) { return false; }

    const lib::u64 l0 = arch::pte_load(arch::pte_pa(l1), v.vpn1);
    if (!arch::pte_is_valid(l0) || arch::pte_is_leaf(l0)) { return false; }

    out_table = arch::pte_pa(l0);
    out_index = v.vpn0;
    return true;
}

} // namespace

namespace {

/* 解除一页映射并回收它背后的帧（若确实映射了）。 */
void unmap_and_free(Address_space& as, lib::u64 va) noexcept
{
    const auto pte = pte_at(as, va);
    if (!pte.has_value()) { return; }
    const lib::u64 pa = arch::pte_pa(pte.value());
    (void)unmap(as, va);
    //  pa == 0 说明这一项是"有效但没有物理页"的条目（v1 不产生它，但解析要稳），
    // 那种情况下没有帧可以归还。
    if (pa != 0) { free_frame(Phys_addr{ pa }); }
}

/* 回滚 [from, to)：把这段里已经映射/分配的页全部退掉。 */
void rollback(Address_space& as, lib::u64 from, lib::u64 to) noexcept
{
    for (lib::u64 va = align_up_page(from); va < to; va += PAGE_SIZE) {
        unmap_and_free(as, va);
    }
}

} // namespace

/**
 * @brief 设置 brk（堆顶）：增长时逐页映射，收缩时逐页解除并回收。
 *
 * @param[in,out] as      目标地址空间；会写它的 brk 字段。
 * @param[in]     new_brk 新堆顶；传 0 表示只查询当前值。
 * @return 成功时给出设置后的 brk（查询时给出当前值）；失败时给出 Map_err。
 *
 * @pre 无（本函数自己判窗口）。
 * @post 成功时要么 brk 完全等于 new_brk，要么什么都没改 —— 中途失败会回滚。
 * @post 新增的每一页都已清零（brk 语义保证新页是零页）。
 * @warning 失败返回时 brk 保持原值 —— V9 的判据（参见 docs/v1/verify/V9.md）
 *          要求"耗尽时 brk 返回原值"；所以调用方不能拿"返回值是错误"当作
 *          "堆没变"之外的假设。
 */
lib::Result<lib::u64, Map_err> brk_set(Address_space& as, lib::u64 new_brk) noexcept
{
    const lib::u64 cur = (as.brk == 0) ? USER_HEAP_BASE : as.brk;

    if (new_brk == 0) { as.brk = cur; return lib::Result<lib::u64, Map_err>{ cur }; }   // 查询
    if (new_brk < USER_HEAP_BASE || new_brk > USER_HEAP_MAX) {
        return lib::Result<lib::u64, Map_err>{ lib::unexpected(Map_err::Out_of_window) };
    }
    if (new_brk == cur) { return lib::Result<lib::u64, Map_err>{ cur }; }

    if (new_brk > cur) {
        lib::u64 va = align_up_page(cur);
        const lib::u64 end = align_up_page(new_brk);
        for (; va < end; va += PAGE_SIZE) {
            const auto f = alloc_frame();
            if (!f.has_value()) {
                rollback(as, cur, va);                    // 耗尽就回到原值
                return lib::Result<lib::u64, Map_err>{ lib::unexpected(Map_err::No_frame) };
            }
            //  新页必须清零（F2 的根因，t10，参见 tools/gates.py 与本文的分区文档）。
            // Linux 的 brk 与 mmap(MAP_ANON) 保证返回零页，而 musl 的 mallocng
            // 依赖这一点：它 mmap 出一组新页后直接把这些字节当 struct meta 读
            // （avail_mask/位域/next）。帧池里的帧是复用的 —— 不清零就会读到
            // 上一个使用者（另一个进程的堆/页表/栈）的残值，mallocng 的不变式
            // 被破坏，它自己的 a_crash() 就来了（实测 PC 0xac1d8，正好落在 mmap
            // 新组的那个函数里）。顺带堵住一条跨进程信息泄漏：不清零的栈/堆会把
            // 别人的数据交给新进程。
            arch::zero_page_pa(f.value().raw);
            const auto m = map(as, va, f.value(), Map_flags{ true, true, false, true });
            if (!m.has_value()) {
                free_frame(f.value());
                rollback(as, cur, va);
                return lib::Result<lib::u64, Map_err>{ lib::unexpected(m.error()) };
            }
        }
    } else {
        //  收缩：逐页解除并回收帧。回收是必须的，否则进程反复 malloc/free 会把
        // 帧池耗干 —— 而 v1 没有 swap，池干就是系统干。
        for (lib::u64 va = align_up_page(new_brk); va < align_up_page(cur); va += PAGE_SIZE) {
            unmap_and_free(as, va);
        }
    }
    as.brk = new_brk;
    return lib::Result<lib::u64, Map_err>{ new_brk };
}

/**
 * @brief 匿名映射：在 mmap 区向上找位置，分配并映射 len 字节（按页取整）。
 *
 * @param[in,out] as  目标地址空间；会推进它的 mmap_top。
 * @param[in]     len 字节数；0 视为非法（没有零长度映射可言）。
 * @return 成功时给出映射的起始 VA（页对齐）；失败时给出 Map_err。
 *
 * @post 成功时 [返回, 返回 + align_up_page(len)) 全部已映射，且每一页都已清零
 *       （MAP_ANONYMOUS 必须返回零页，理由同 brk_set）。
 * @post 失败时已映射的页全部回滚，mmap_top 不动。
 * @note mmap_top 是 bump 指针：只增不减（munmap 不回收这上面的位置），
 *       这是 v1 的取舍 —— 简单，且不会把已给出的地址二次分配出去。
 */
lib::Result<lib::u64, Map_err> mmap_anon(Address_space& as, lib::u64 len) noexcept
{
    if (len == 0) {
        return lib::Result<lib::u64, Map_err>{ lib::unexpected(Map_err::Misaligned) };
    }
    /* 对齐之前先挡溢出：`align_up_page(len)` 在 `len` 接近上界时回绕成 0，
     * 于是 `end == base`，下面两道检查都放行 —— 一页没映射却返回成功地址。
     * 只判 `end < base` 挡不住这种情况，因为回绕发生在对齐里、不在加法里。 */
    if (len > max_alignable_len()) {
        return lib::Result<lib::u64, Map_err>{ lib::unexpected(Map_err::Out_of_window) };
    }
    const lib::u64 base = align_up_page(as.mmap_top == 0 ? USER_MMAP_BASE : as.mmap_top);
    const lib::u64 end  = base + align_up_page(len);
    //  end < base 是回绕：base 已经接近 u64 上界时 base + len 会绕回来，
    // 只判 end > USER_LIMIT 会被绕过的值骗过去。
    if (end > USER_LIMIT || end < base) {                 // 越界或回绕
        return lib::Result<lib::u64, Map_err>{ lib::unexpected(Map_err::Out_of_window) };
    }

    for (lib::u64 va = base; va < end; va += PAGE_SIZE) {
        const auto f = alloc_frame();
        if (!f.has_value()) {
            rollback(as, base, va);
            return lib::Result<lib::u64, Map_err>{ lib::unexpected(Map_err::No_frame) };
        }
        /* 同 brk_set：MAP_ANONYMOUS 必须返回零页，理由见那里的长说明。 */
        arch::zero_page_pa(f.value().raw);
        const auto m = map(as, va, f.value(), Map_flags{ true, true, false, true });
        if (!m.has_value()) {
            free_frame(f.value());
            rollback(as, base, va);
            return lib::Result<lib::u64, Map_err>{ lib::unexpected(m.error()) };
        }
    }
    as.mmap_top = end;
    return lib::Result<lib::u64, Map_err>{ base };
}

/**
 * @brief 解除 [va, va+len) 的匿名映射，并回收其中的帧。
 *
 * @param[in,out] as  目标地址空间。
 * @param[in]     va  起始地址（向下取整到页）。
 * @param[in]     len 字节数；0 视为非法。
 * @return 成功时返回 Unit；窗口外或回绕时返回 Out_of_window。
 *
 * @post 区间覆盖到的每一页都被解除；其中映射过的帧已归还帧池。
 * @note 范围之外（没有映射的页）是静默跳过的：munmap 允许解除没映射过的区间，
 *       这也是 Linux 的行为；只有整个区间越出用户窗口才算错。
 */
lib::Result<lib::Unit, Map_err> munmap_anon(Address_space& as, lib::u64 va, lib::u64 len) noexcept
{
    if (len == 0) {
        return lib::Result<lib::Unit, Map_err>{ lib::unexpected(Map_err::Misaligned) };
    }
    /* 这里有两处回绕：`va + len` 自己会绕，`align_up_page` 也会。
     * 先挡加法，再用同一个上界挡对齐。 */
    if (va > ~lib::u64{ 0 } - len || va + len > max_alignable_len()) {
        return lib::Result<lib::Unit, Map_err>{ lib::unexpected(Map_err::Out_of_window) };
    }
    const lib::u64 beg = align_down_page(va);
    const lib::u64 end = align_up_page(va + len);
    if (end > USER_LIMIT || end < beg) {
        return lib::Result<lib::Unit, Map_err>{ lib::unexpected(Map_err::Out_of_window) };
    }
    for (lib::u64 p = beg; p < end; p += PAGE_SIZE) { unmap_and_free(as, p); }
    return lib::Result<lib::Unit, Map_err>{ lib::Unit{} };
}

/**
 * @brief 给一个地址空间配上用户栈（USER_STACK_PAGES 页）。
 *
 * @param[in,out] as 目标地址空间。
 * @return 成功时给出栈顶地址（栈按满降序用，所以这是初始 sp）；
 *         失败时给出 Map_err。
 *
 * @post 成功时栈区的每一页都已映射为用户可读写、且已清零。
 * @warning 失败时不回滚已经映射的页：调用方在装载失败时会丢掉整个地址空间。
 */
lib::Result<lib::u64, Map_err> map_user_stack(Address_space& as) noexcept
{
    for (lib::u64 i = 0; i < USER_STACK_PAGES; ++i) {
        const auto f = alloc_frame();
        if (!f.has_value()) {
            return lib::Result<lib::u64, Map_err>{ lib::unexpected(Map_err::No_frame) };
        }
        //  同一条纪律：新栈页清零（否则新进程能读到上一个进程的栈残值，
        // 而且 musl 起动时对栈尾的若干假设会踩到非零垃圾）。
        arch::zero_page_pa(f.value().raw);
        const auto m = map(as, USER_STACK_BASE + i * PAGE_SIZE, f.value(),
                           Map_flags{ true, true, false, true });
        if (!m.has_value()) {
            free_frame(f.value());
            return lib::Result<lib::u64, Map_err>{ lib::unexpected(m.error()) };
        }
    }
    return lib::Result<lib::u64, Map_err>{ USER_STACK_BASE + USER_STACK_PAGES * PAGE_SIZE };
}

/**
 * @brief 映射信号返回蹦床页（内容：addi a7,zero,139 加一条 ecall）。
 *
 * @param[in,out] as 目标地址空间。
 * @return 成功时返回 Unit；失败时给出 Map_err。
 *
 * @post 成功时 USER_TRAMPOLINE 处有一页只读可执行的映射，页首是那两条指令。
 * @warning 信号处理器返回后落到这里发起 rt_sigreturn；于是每个用户地址空间
 *          都要有一份（execve 换空间时必须重新映射，否则返回蹦床时会页错误）。
 */
lib::Result<lib::Unit, Map_err> map_signal_trampoline(Address_space& as) noexcept
{
    const auto f = alloc_frame();
    if (!f.has_value()) {
        return lib::Result<lib::Unit, Map_err>{ lib::unexpected(Map_err::No_frame) };
    }
    arch::zero_page_pa(f.value().raw);
    //  两条指令写进帧的头部。写物理帧走直映射 ——
    // 只能经 arch 的 store 接口（cast 禁令：本文件不得有 reinterpret_cast）。
    arch::store_u32(direct_kva(f.value().raw), Trampoline_insn0);
    arch::store_u32(direct_kva(f.value().raw) + 4, Trampoline_insn1);
    /* 取指前必须让 I-cache 看到刚写的字节（帧是复用来的，可能刚被别人取指过）。 */
    arch::fence_i();
    //  只读可执行：蹦床不需要可写，写成"只 X"也不行（取指前要能读页表项）——
    // R+X 是 Linux vDSO 页的同一组位。
    const auto m = map(as, USER_TRAMPOLINE, f.value(), Map_flags{ true, false, true, true });
    if (!m.has_value()) {
        free_frame(f.value());
        return lib::Result<lib::Unit, Map_err>{ lib::unexpected(m.error()) };
    }
    return lib::Result<lib::Unit, Map_err>{ lib::Unit{} };
}

/**
 * @brief 改一段已映射用户页的权限（mprotect 的机制）。
 *
 * @param[in,out] as  目标地址空间。
 * @param[in]     va  起始地址，必须页对齐。
 * @param[in]     len 字节数，必须非 0 且页对齐。
 * @param[in]     f   新的权限（user 位恒按 true 处理 —— 只改用户页）。
 * @return 成功时返回 Unit；对齐错回 Misaligned、权限组合非法回 Bad_flags、
 *         区间内有不存在的页或内核页回 Not_mapped。
 *
 * @pre 区间内每一页都必须已有 U=1 的叶映射；本函数不分配、不实现写时复制。
 * @post 成功时区间内每一页的 R/W/X 都等于请求值，A/D 位保持原样。
 * @note 校验整段之后再改（两趟循环）：中途失败会让"改了一半"变成可观察状态，
 *       而 mprotect 的语义是原子的。
 */
lib::Result<lib::Unit, Map_err>
protect(Address_space& as, lib::u64 va, lib::u64 len, Map_flags f) noexcept
{
    if (va % PAGE_SIZE != 0 || len == 0 || len % PAGE_SIZE != 0) {
        return lib::Result<lib::Unit, Map_err>{ lib::unexpected(Map_err::Misaligned) };
    }
    //  Bad_flags 的判定与 map 共用一份（pte_bits_for）——
    // "W 而无 R" 这种非法组合只在一处判，不会漂移。
    const auto bits = pte_bits_for(Map_flags{ f.read, f.write, f.execute, true });
    if (!bits.has_value()) {
        return lib::Result<lib::Unit, Map_err>{ lib::unexpected(bits.error()) };
    }
    const lib::u64 flags = bits.value();

    /* 先整段校验再改：中途失败会让"改了一半"变成可观察状态。 */
    for (lib::u64 p = va; p < va + len; p += PAGE_SIZE) {
        const auto cur = pte_at(as, p);
        if (!cur.has_value() || !arch::pte_is_user(cur.value())) {
            return lib::Result<lib::Unit, Map_err>{ lib::unexpected(Map_err::Not_mapped) };
        }
    }
    for (lib::u64 p = va; p < va + len; p += PAGE_SIZE) {
        const auto cur = pte_at(as, p);
        const lib::u64 pa = arch::pte_pa(cur.value());
        lib::u64 table = 0;
        lib::usize idx = 0;
        //  第二趟会重新走一遍表；这里返回失败是不可能的（第一趟刚查过），
        // 但保留分支以防将来两趟之间出现别的调用者改表。
        if (!walk_to_leaf_table(as, p, table, idx)) {
            return lib::Result<lib::Unit, Map_err>{ lib::unexpected(Map_err::Not_mapped) };
        }
        /* 保留 Accessed/Dirty：它们由硬件维护，抹掉只会让下一次访问重设一遍。 */
        const lib::u64 keep = cur.value() & (arch::PteAccessed | arch::PteDirty);
        arch::pte_store(table, idx, arch::make_leaf_pte(pa, flags | keep));
    }
    arch::sfence_vma_all();
    return lib::Result<lib::Unit, Map_err>{ lib::Unit{} };
}

/* ---- 当前用户地址空间 ---- */

namespace {
//  当前用户地址空间这个可变状态的唯一所有者（F4，参见 tools/gates.py）。
// 放在模块内部而不是导出指针：调用方拿不到裸指针，只能经下面的接口操作，
// 于是"谁改了它"永远只有一个答案。
constinit Address_space g_user{};
constinit bool          g_user_installed = false;
} // namespace

/**
 * @brief 装入当前用户地址空间（组合根在进用户态之前调用）。
 *
 * @param[in] as 要装入的地址空间，按值传递（模块持有一份副本，不持有调用方的指针）。
 *
 * @post 此后 user_* 系列与 user_ok 都以它为操作对象，且 satp 已指向它的根表。
 * @warning 只在"马上要进用户态"时调用：装入之后内核自己的映射仍在内核半边里，
 *          但当前 satp 换成了这张表（内核半边的克隆必须已经存在）。
 */
void install_user_space(Address_space as) noexcept
{
    g_user = as;
    g_user_installed = true;
    arch::install_satp(as.root.raw);
}

/** @brief 当前是否已装入用户地址空间。 */
bool user_space_installed() noexcept { return g_user_installed; }

/** @brief 当前用户地址空间的根表物理地址（诊断与验收用）。 */
lib::u64 user_space_root() noexcept { return g_user.root.raw; }

/**
 * @brief 在已装入的用户地址空间上设 brk（brk_set 的用户态入口）。
 *
 * @return 与 brk_set 相同；没有装入用户空间时回 No_frame
 *         （此时没有"当前进程的堆"可言，调用点翻成失败）。
 */
lib::Result<lib::u64, Map_err> user_brk(lib::u64 new_brk) noexcept
{
    if (!g_user_installed) {
        return lib::Result<lib::u64, Map_err>{ lib::unexpected(Map_err::No_frame) };
    }
    return brk_set(g_user, new_brk);
}

/**
 * @brief 在已装入的用户地址空间上做匿名映射。
 *
 * @return 与 mmap_anon 相同；没有装入用户空间时回 No_frame。
 */
lib::Result<lib::u64, Map_err> user_mmap(lib::u64 len) noexcept
{
    if (!g_user_installed) {
        return lib::Result<lib::u64, Map_err>{ lib::unexpected(Map_err::No_frame) };
    }
    return mmap_anon(g_user, len);
}

/**
 * @brief 在已装入的用户地址空间上解除匿名映射。
 *
 * @return 与 munmap_anon 相同；没有装入用户空间时回 No_frame。
 */
lib::Result<lib::Unit, Map_err> user_munmap(lib::u64 va, lib::u64 len) noexcept
{
    if (!g_user_installed) {
        return lib::Result<lib::Unit, Map_err>{ lib::unexpected(Map_err::No_frame) };
    }
    return munmap_anon(g_user, va, len);
}

/**
 * @brief 卸下当前用户地址空间，并把 satp 换回引导根表。
 *
 * @post 此后 user_* 系列与 user_ok 都以"没有当前用户空间"作答。
 * @note 换回引导表是必须的：进程退出后再跑内核代码时，satp 指向的必须还是
 *       一张包含内核映射、且不依赖任何进程的表。
 */
void uninstall_user_space() noexcept
{
    g_user_installed = false;
    arch::install_satp(arch::boot_root_pa());
}

/**
 * @brief 当前地址空间，即 satp 指向的那张表。
 *
 * @return 引导根表对应的 Address_space（v1 的调用者只有引导期与诊断）。
 * @warning 这不是"当前进程的用户空间"！用户空间要用 g_user（install_user_space 装入的
 *          那一份）—— 引导根表里没有用户的叶 PTE，拿它去查用户指针会全判失败。
 */
Address_space current_address_space() noexcept
{
    return Address_space{ Phys_addr{ arch::boot_root_pa() } };
}

/**
 * @brief 新建一张空的根表，返回它的地址空间。
 *
 * @return 成功时给出 root 指向新帧的 Address_space；取不到帧时回 No_frame。
 *
 * @post 成功时根表整张已清零（没有任何映射）。
 * @note 这个空间不含内核映射，切 satp 过去内核自己就跑不动了 ——
 *       要拿去跑用户程序请用 create_user_address_space。
 */
lib::Result<Address_space, Map_err> create_address_space() noexcept
{
    const auto frame = alloc_frame();
    if (!frame.has_value()) {
        return lib::Result<Address_space, Map_err>{ lib::unexpected(Map_err::No_frame) };
    }
    arch::pte_table_zero(frame.value().raw);
    return lib::Result<Address_space, Map_err>{ Address_space{ frame.value() } };
}

/**
 * @brief 建一个用户可用的地址空间：新根表加内核半边的克隆。
 *
 * @return 成功时给出可直接跑用户程序的 Address_space；取不到帧时回 No_frame。
 *
 * @post 新根表的上半天与引导根表逐项相同（内核代码/数据/直映射都还在），
 *       下半天为空（等 load_elf 与 map_user_stack 去填）。
 * @warning 不克隆内核映射的话，一旦 satp 切过去内核自己就跑不动了
 *          （这是 V4 记录里点名的那笔债，参见 docs/v1/verify/V4.md）。
 */
lib::Result<Address_space, Map_err> create_user_address_space() noexcept
{
    const auto as = create_address_space();
    if (!as.has_value()) {
        return lib::Result<Address_space, Map_err>{ lib::unexpected(as.error()) };
    }

    //  上半天的根表项整段搬过来。下标从哪里开始是算出来的，不是记下来的：
    // USER_LIMIT >> 30 正好是第一个属于上半天（内核）的 VPN2。
    // 不逐项判断"这个内核项有没有用"：那是要靠人记住常量的活，
    // 整段复制是结构性的，不会因为加了新窗口而漏掉。
    const lib::usize kernel_from = static_cast<lib::usize>(USER_LIMIT >> 30);
    for (lib::usize i = kernel_from; i < arch::Pte_per_table; ++i) {
        const lib::u64 e = arch::pte_load(arch::boot_root_pa(), i);
        if (e != 0) { arch::pte_store(as.value().root.raw, i, e); }
    }
    return as;
}

/**
 * @brief 建立一页映射：VA 到物理帧，按标志配上权限。
 *
 * @param[in,out] as 目标地址空间；会按需分配中间页表帧。
 * @param[in]     va 虚拟地址，必须页对齐。
 * @param[in]     pa 物理帧地址，必须页对齐。
 * @param[in]     f  权限与归属；user 为真时 va 必须落在用户窗口内。
 * @return 成功时返回 Unit；失败时给出 Map_err（Out_of_window / Misaligned /
 *         No_frame / Bad_flags / Huge_page / Already_mapped）。
 *
 * @pre as.root 非 0（已创建）。
 * @post 成功时该 va 有一张叶 PTE，且已做 TLB 刷新。
 * @post 失败时不改变任何映射；descend 中途新建的中间表会被留下（无害：
 *       空表不占语义，unmap 只清叶）。
 * @note 这里用的是 ADR-0011 §1.2 的正向区间检查（R4 隔离漏洞的根因修正，参见
 *       docs/adr/0011-地址窗口划分.md）：
 *       旧规则是"va 不在内核窗口内就放行"（负向），于是 U=1 的叶可以落在任何
 *       低地址（包括 PLIC 所在的 0x0C00_0000）；现在是"U=1 的 va 必须落在
 *       用户窗口内"，一条区间比较，没有旁路。
 */
lib::Result<lib::Unit, Map_err> map(Address_space& as, lib::u64 va, Phys_addr pa,
                                    Map_flags f) noexcept
{
    /* 正向检查：用户映射必须落在用户窗口内，而不是"不在内核窗口内就放行"。 */
    if (f.user && !in_user_window(va)) {
        return lib::Result<lib::Unit, Map_err>{ lib::unexpected(Map_err::Out_of_window) };
    }

    if (((va | pa.raw) & (PAGE_SIZE - 1)) != 0) {
        return lib::Result<lib::Unit, Map_err>{ lib::unexpected(Map_err::Misaligned) };
    }
    if (as.root.raw == 0) {
        return lib::Result<lib::Unit, Map_err>{ lib::unexpected(Map_err::No_frame) };
    }

    const auto bits = pte_bits_for(f);
    if (!bits.has_value()) {
        return lib::Result<lib::Unit, Map_err>{ lib::unexpected(bits.error()) };
    }

    const auto v = decompose(va);

    const auto l1 = descend(as.root.raw, v.vpn2);
    if (!l1.has_value()) {
        return lib::Result<lib::Unit, Map_err>{ lib::unexpected(l1.error()) };
    }
    const auto l0 = descend(l1.value(), v.vpn1);
    if (!l0.has_value()) {
        return lib::Result<lib::Unit, Map_err>{ lib::unexpected(l0.error()) };
    }

    //  已有映射就报 Already_mapped，而不是覆盖：v1 不支持"改映射"，
    // 覆盖会让原来那帧的持有者（可能是另一个进程）失去唯一的引用。
    if (arch::pte_is_valid(arch::pte_load(l0.value(), v.vpn0))) {
        return lib::Result<lib::Unit, Map_err>{ lib::unexpected(Map_err::Already_mapped) };
    }
    arch::pte_store(l0.value(), v.vpn0, arch::make_leaf_pte(pa.raw, bits.value()));

    //  TLB：改了叶，且可能新建了非叶 —— 保守地全量刷新（规范允许过度刷新）。
    // 01-vm §1.5 的四条规则允许"一律 sfence.vma(0,0)"作为合法降级实现。
    arch::sfence_vma_all();
    return lib::Result<lib::Unit, Map_err>{ lib::Unit{} };
}

/**
 * @brief 解除一页映射（只清叶；v1 不回收空的中间表）。
 *
 * @param[in,out] as 目标地址空间。
 * @param[in]     va 虚拟地址；不要求页对齐（分解时只看页号）。
 * @return 成功时返回 Unit；没有中间表或该页无有效叶时回 Not_mapped。
 *
 * @post 成功时该 va 的叶 PTE 已被清零，且已按地址刷新 TLB。
 * @note 只刷这一个地址，而不是全量：解除是高频操作，而这里改动的只有一张叶。
 */
lib::Result<lib::Unit, Map_err> unmap(Address_space& as, lib::u64 va) noexcept
{
    lib::u64 table = 0;
    lib::usize idx = 0;
    if (!walk_to_leaf_table(as, va, table, idx)) {
        return lib::Result<lib::Unit, Map_err>{ lib::unexpected(Map_err::Not_mapped) };
    }
    if (!arch::pte_is_valid(arch::pte_load(table, idx))) {
        return lib::Result<lib::Unit, Map_err>{ lib::unexpected(Map_err::Not_mapped) };
    }
    arch::pte_store(table, idx, 0);
    arch::sfence_vma_addr(va);
    return lib::Result<lib::Unit, Map_err>{ lib::Unit{} };
}

/**
 * @brief 查该 va 的叶 PTE（只读，诊断与验收用）。
 *
 * @return 有有效叶时给出该 PTE 的原始值；没有映射（或没有中间表）时空 Optional。
 * @note 只判"有效"，不判 U 位 —— U=1 的判定在 user_ok 里单独做。
 *       调用方不能拿非空当"用户可用"的证据。
 */
lib::Optional<lib::u64> pte_at(Address_space const& as, lib::u64 va) noexcept
{
    lib::u64 table = 0;
    lib::usize idx = 0;
    if (!walk_to_leaf_table(as, va, table, idx)) { return lib::Optional<lib::u64>{}; }

    const lib::u64 leaf = arch::pte_load(table, idx);
    if (!arch::pte_is_valid(leaf)) { return lib::Optional<lib::u64>{}; }
    return lib::Optional<lib::u64>{ leaf };
}

/**
 * @brief 该 va 是否有有效叶映射。
 *
 * @return true 表示有叶；注意 U=0 的内核映射也会让它返回真。
 */
bool is_mapped(Address_space const& as, lib::u64 va) noexcept
{
    return pte_at(as, va).has_value();
}

/**
 * @brief 用户指针校验（"用户给了地址"的唯一闸门）：这段 [uva, uva+len) 是否可由内核
 *        代表用户访问。
 *
 * @param[in] uva   用户给的起始地址。
 * @param[in] len   字节数；0 表示不触碰任何页，直接放行。
 * @param[in] write true 表示这次访问要写（要求叶可写）。
 * @return true 表示整段都可以访问；否则 false（调用点翻成 -EFAULT）。
 *
 * @pre 必须先 install_user_space；没有装入时一律返回 false。
 * @post 返回 true 时，区间覆盖到的每一页都存在、都是 U=1 的叶、且在 write 时可写。
 * @warning 必须走已安装的那个用户地址空间（g_user），不能用 current_address_space()：
 *          后者返回的是引导根表（boot_root_pa），里面根本没有用户的叶 PTE，
 *          于是每页都查不到、对一切用户指针都返回 false（实测：init 的第一次
 *          write 就被判成 -EFAULT，整个用户态静默失败）。
 *          "当前地址空间"这个词在本模块里有两个含义（引导页表与已安装的用户空间），
 *          这里要的是后者；完整的判据说明见 address_space.hpp。
 * @note 为什么必须有它（参见 P0-6）：arch::copy_from_user / copy_to_user 只切
 *       sstatus.SUM，不做任何地址校验 —— 而 SUM 管的是"U=1 的页能否被 S 模式
 *       访问"，U=0 的内核页本来就允许 S 模式访问。于是"用户给的地址"会直接落到
 *       内核内存上，一条系统调用就能读写内核（旧实现里 read 完全没校验过 a1；
 *       而 user_ok 的旧实现只查"数值在窗口内"，那对内核页毫无约束）。
 */
bool user_ok(lib::u64 uva, lib::u64 len, bool write) noexcept
{
    if (len == 0) { return true; }                       // 零长度：不触碰任何页
    if (uva + len < uva) { return false; }                // 回绕
    if (!in_user_window(uva) || !in_user_window(uva + len - 1)) { return false; }
    if (!g_user_installed || g_user.root.raw == 0) { return false; }

    const lib::u64 beg = align_down_page(uva);
    const lib::u64 end = align_up_page(uva + len);
    for (lib::u64 p = beg; p < end; p += PAGE_SIZE) {
        const auto leaf = pte_at(g_user, p);
        if (!leaf.has_value()) { return false; }                           // 未映射
        if (!arch::pte_is_user(leaf.value())) { return false; }             // U=0 就是内核页，拒绝
        if (write && !arch::pte_is_writable(leaf.value())) { return false; }
    }
    return true;
}

} // namespace kernel::vm
