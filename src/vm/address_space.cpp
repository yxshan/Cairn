#include <kernel/arch/csr.hpp>        // sfence.vma：vm 决定时机，arch 执行（ADR-0015 §1.6）
#include <kernel/arch/riscv64/pte.hpp>
#include <kernel/arch/layout.hpp>
#include <kernel/vm/address_space.hpp>
#include <kernel/vm/core_vaddr.hpp>

/* vm 的副作用外壳：页表遍历与安装（F1）。*/

namespace kernel::vm {

namespace {

/* 向下走一级：返回下一级页表的**物理地址**；该级不存在则新建一个。
 * （v1 不创建也不接受大页 —— 撞上大页时报 `Huge_page` 而不是悄悄覆盖。） */
lib::Result<lib::u64, Map_err> descend(lib::u64 table_pa, lib::usize idx) noexcept
{
    const lib::u64 entry = arch::pte_load(table_pa, idx);

    if (arch::pte_is_valid(entry)) {
        if (arch::pte_is_leaf(entry)) {
            return lib::Result<lib::u64, Map_err>{ lib::unexpected(Map_err::Huge_page) };
        }
        return lib::Result<lib::u64, Map_err>{ arch::pte_pa(entry) };
    }

    const auto frame = alloc_frame();
    if (!frame.has_value()) {
        return lib::Result<lib::u64, Map_err>{ lib::unexpected(Map_err::No_frame) };
    }
    arch::pte_table_zero(frame.value().raw);
    arch::pte_store(table_pa, idx, arch::make_table_pte(frame.value().raw));
    return lib::Result<lib::u64, Map_err>{ frame.value().raw };
}

/* 走到该 va 的**叶所在的那张表**；任一级不存在则返回 `false`（不分配）。 */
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
    if (pa != 0) { free_frame(Phys_addr{ pa }); }
}

/* 回滚 `[from, to)`：把这段里已经映射/分配的页全部退掉。 */
void rollback(Address_space& as, lib::u64 from, lib::u64 to) noexcept
{
    for (lib::u64 va = align_up_page(from); va < to; va += PAGE_SIZE) {
        unmap_and_free(as, va);
    }
}

} // namespace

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
                rollback(as, cur, va);                    // ★ 耗尽就回到原值
                return lib::Result<lib::u64, Map_err>{ lib::unexpected(Map_err::No_frame) };
            }
            /* ★★ F2 的根因（t10）：**新页必须清零**。Linux 的 `brk` 与 `mmap(MAP_ANON)`
             *   保证返回零页，而 musl 的 mallocng **依赖**这一点：它 mmap 出一组新页后
             *   直接把这些字节当 `struct meta` 读（`avail_mask`/位域/`next`）。
             *   帧池里的帧是**复用**的 —— 不清零就会读到上一个使用者（另一个进程的
             *   堆/页表/栈）的残值 ⇒ mallocng 的不变式被破坏 ⇒ 它自己的 `a_crash()`
             *   （实测 PC 0xac1d8，正好落在 mmap 新组的那个函数里）。
             *   顺带堵住一条**跨进程信息泄漏**：不清零的栈/堆会把别人的数据交给新进程。 */
            arch::zero_page_pa(f.value().raw);
            const auto m = map(as, va, f.value(), Map_flags{ true, true, false, true });
            if (!m.has_value()) {
                free_frame(f.value());
                rollback(as, cur, va);
                return lib::Result<lib::u64, Map_err>{ lib::unexpected(m.error()) };
            }
        }
    } else {
        for (lib::u64 va = align_up_page(new_brk); va < align_up_page(cur); va += PAGE_SIZE) {
            unmap_and_free(as, va);
        }
    }
    as.brk = new_brk;
    return lib::Result<lib::u64, Map_err>{ new_brk };
}

lib::Result<lib::u64, Map_err> mmap_anon(Address_space& as, lib::u64 len) noexcept
{
    if (len == 0) {
        return lib::Result<lib::u64, Map_err>{ lib::unexpected(Map_err::Misaligned) };
    }
    const lib::u64 base = align_up_page(as.mmap_top == 0 ? USER_MMAP_BASE : as.mmap_top);
    const lib::u64 end  = base + align_up_page(len);
    if (end > USER_LIMIT || end < base) {                 // 越界或回绕
        return lib::Result<lib::u64, Map_err>{ lib::unexpected(Map_err::Out_of_window) };
    }

    for (lib::u64 va = base; va < end; va += PAGE_SIZE) {
        const auto f = alloc_frame();
        if (!f.has_value()) {
            rollback(as, base, va);
            return lib::Result<lib::u64, Map_err>{ lib::unexpected(Map_err::No_frame) };
        }
        /* ★★ F2 的根因：`MAP_ANONYMOUS` **必须**返回零页（见 `brk_set` 的说明）。 */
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

lib::Result<lib::Unit, Map_err> munmap_anon(Address_space& as, lib::u64 va, lib::u64 len) noexcept
{
    if (len == 0) {
        return lib::Result<lib::Unit, Map_err>{ lib::unexpected(Map_err::Misaligned) };
    }
    const lib::u64 beg = align_down_page(va);
    const lib::u64 end = align_up_page(va + len);
    if (end > USER_LIMIT || end < beg) {
        return lib::Result<lib::Unit, Map_err>{ lib::unexpected(Map_err::Out_of_window) };
    }
    for (lib::u64 p = beg; p < end; p += PAGE_SIZE) { unmap_and_free(as, p); }
    return lib::Result<lib::Unit, Map_err>{ lib::Unit{} };
}

lib::Result<lib::u64, Map_err> map_user_stack(Address_space& as) noexcept
{
    for (lib::u64 i = 0; i < USER_STACK_PAGES; ++i) {
        const auto f = alloc_frame();
        if (!f.has_value()) {
            return lib::Result<lib::u64, Map_err>{ lib::unexpected(Map_err::No_frame) };
        }
        /* ★ 同一条纪律：新栈页清零（否则新进程能读到**上一个进程**的栈残值，
         *   而且 musl 起动时对栈尾的若干假设会踩到非零垃圾）。 */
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

lib::Result<lib::Unit, Map_err> map_signal_trampoline(Address_space& as) noexcept
{
    const auto f = alloc_frame();
    if (!f.has_value()) {
        return lib::Result<lib::Unit, Map_err>{ lib::unexpected(Map_err::No_frame) };
    }
    arch::zero_page_pa(f.value().raw);
    /* 两条指令写进帧的头部。写物理帧走直映射 ——
     * 只能经 `arch` 的 store 接口（cast 禁令：本文件不得有 reinterpret_cast）。 */
    arch::store_u32(direct_kva(f.value().raw), Trampoline_insn0);
    arch::store_u32(direct_kva(f.value().raw) + 4, Trampoline_insn1);
    /* 取指前必须让 I-cache 看到刚写的字节（帧是复用来的，可能刚被别人取指过）。 */
    arch::fence_i();
    /* 只读可执行：蹦床不需要可写，写成"只 X"也不行（取指前要能读页表项）——
     * R+X 是 Linux vDSO 页的同一组位。 */
    const auto m = map(as, USER_TRAMPOLINE, f.value(), Map_flags{ true, false, true, true });
    if (!m.has_value()) {
        free_frame(f.value());
        return lib::Result<lib::Unit, Map_err>{ lib::unexpected(m.error()) };
    }
    return lib::Result<lib::Unit, Map_err>{ lib::Unit{} };
}

lib::Result<lib::Unit, Map_err>
protect(Address_space& as, lib::u64 va, lib::u64 len, Map_flags f) noexcept
{
    if (va % PAGE_SIZE != 0 || len == 0 || len % PAGE_SIZE != 0) {
        return lib::Result<lib::Unit, Map_err>{ lib::unexpected(Map_err::Misaligned) };
    }
    /* `Bad_flags` 的判定与 `map` 共用一份（`pte_bits_for`）——
     * "W 而无 R" 这种非法组合只在一处判，不会漂移。 */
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
constinit Address_space g_user{};
constinit bool          g_user_installed = false;
} // namespace

void install_user_space(Address_space as) noexcept
{
    g_user = as;
    g_user_installed = true;
    arch::install_satp(as.root.raw);
}

bool user_space_installed() noexcept { return g_user_installed; }

lib::u64 user_space_root() noexcept { return g_user.root.raw; }

lib::Result<lib::u64, Map_err> user_brk(lib::u64 new_brk) noexcept
{
    if (!g_user_installed) {
        return lib::Result<lib::u64, Map_err>{ lib::unexpected(Map_err::No_frame) };
    }
    return brk_set(g_user, new_brk);
}

lib::Result<lib::u64, Map_err> user_mmap(lib::u64 len) noexcept
{
    if (!g_user_installed) {
        return lib::Result<lib::u64, Map_err>{ lib::unexpected(Map_err::No_frame) };
    }
    return mmap_anon(g_user, len);
}

lib::Result<lib::Unit, Map_err> user_munmap(lib::u64 va, lib::u64 len) noexcept
{
    if (!g_user_installed) {
        return lib::Result<lib::Unit, Map_err>{ lib::unexpected(Map_err::No_frame) };
    }
    return munmap_anon(g_user, va, len);
}

void uninstall_user_space() noexcept
{
    g_user_installed = false;
    arch::install_satp(arch::boot_root_pa());
}

Address_space current_address_space() noexcept
{
    return Address_space{ Phys_addr{ arch::boot_root_pa() } };
}

lib::Result<Address_space, Map_err> create_address_space() noexcept
{
    const auto frame = alloc_frame();
    if (!frame.has_value()) {
        return lib::Result<Address_space, Map_err>{ lib::unexpected(Map_err::No_frame) };
    }
    arch::pte_table_zero(frame.value().raw);
    return lib::Result<Address_space, Map_err>{ Address_space{ frame.value() } };
}

lib::Result<Address_space, Map_err> create_user_address_space() noexcept
{
    const auto as = create_address_space();
    if (!as.has_value()) {
        return lib::Result<Address_space, Map_err>{ lib::unexpected(as.error()) };
    }

    /* 上半天的根表项整段搬过来。下标从哪里开始是**算出来的**，不是记下来的：
     * `USER_LIMIT >> 30` 正好是第一个属于上半天（内核）的 VPN2。 */
    const lib::usize kernel_from = static_cast<lib::usize>(USER_LIMIT >> 30);
    for (lib::usize i = kernel_from; i < arch::Pte_per_table; ++i) {
        const lib::u64 e = arch::pte_load(arch::boot_root_pa(), i);
        if (e != 0) { arch::pte_store(as.value().root.raw, i, e); }
    }
    return as;
}

lib::Result<lib::Unit, Map_err> map(Address_space& as, lib::u64 va, Phys_addr pa,
                                    Map_flags f) noexcept
{
    /* ★★ ADR-0011 §1.2 的**正向**区间检查 —— R4 隔离漏洞的根因修正。
     *     旧规则是"va 不在内核窗口内就放行"（负向），于是 U=1 的叶可以落在
     *     任何低地址（包括 PLIC 所在的 0x0C00_0000）；这里是"U=1 的 va
     *     **必须**落在用户窗口内"，一条区间比较，没有旁路。 */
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

    if (arch::pte_is_valid(arch::pte_load(l0.value(), v.vpn0))) {
        return lib::Result<lib::Unit, Map_err>{ lib::unexpected(Map_err::Already_mapped) };
    }
    arch::pte_store(l0.value(), v.vpn0, arch::make_leaf_pte(pa.raw, bits.value()));

    /* TLB：改了叶，且可能新建了非叶 —— 保守地全量刷新（规范允许过度刷新）。
     * 01-vm §1.5 的四条规则允许"一律 sfence.vma(0,0)"作为合法降级实现。 */
    arch::sfence_vma_all();
    return lib::Result<lib::Unit, Map_err>{ lib::Unit{} };
}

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

lib::Optional<lib::u64> pte_at(Address_space const& as, lib::u64 va) noexcept
{
    lib::u64 table = 0;
    lib::usize idx = 0;
    if (!walk_to_leaf_table(as, va, table, idx)) { return lib::Optional<lib::u64>{}; }

    const lib::u64 leaf = arch::pte_load(table, idx);
    if (!arch::pte_is_valid(leaf)) { return lib::Optional<lib::u64>{}; }
    return lib::Optional<lib::u64>{ leaf };
}

bool is_mapped(Address_space const& as, lib::u64 va) noexcept
{
    return pte_at(as, va).has_value();
}

/* ★ P0-6：用户指针校验（"用户给了地址"的唯一闸门）。
 * 见 `address_space.hpp` 的说明 —— 旧实现只查"数值在窗口内"，而那对内核页毫无约束。
 *
 * ⚠️ **必须走已安装的那个用户地址空间**（`g_user`），不能用 `current_address_space()`：
 *    后者返回的是**引导根表**（`boot_root_pa`），里面根本没有用户的叶 PTE ⇒
 *    每页都查不到 ⇒ 它对一切用户指针都返回 false（实测：init 的第一次 `write` 就被
 *    判成 `-EFAULT`，整个用户态静默失败）。`code` 里"当前地址空间"这个词在本模块里
 *    有两个含义（引导页表 vs 已安装的用户空间），这里要的是后者。 */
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
        if (!arch::pte_is_user(leaf.value())) { return false; }             // ★ U=0 ⇒ 内核页，拒绝
        if (write && !arch::pte_is_writable(leaf.value())) { return false; }
    }
    return true;
}

} // namespace kernel::vm
