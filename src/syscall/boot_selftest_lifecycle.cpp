/**
 * @brief 引导自检：进程失败所有权、复制用户页失败回收及收尸时的父能力归还。
 * @resp    使用真实用户页表、物理帧和能力空间，检查失败时资源仍归调用方、
 *          临时子进程不残留、复制部分失败不泄漏，以及 reap 后父能力槽与帧数恢复。
 * @nonresp 不模拟页表访问，不进入用户态，不负责启动编排，也不修正被测实现。
 * @onfail  返回 false 并保留具体失败项，由启动编排决定停止。
 */

#include <kernel/arch/mem.hpp>
#include <kernel/arch/riscv64/pte.hpp>
#include <kernel/lib/console.hpp>
#include <kernel/proc/proc.hpp>
#include <kernel/vm/address_space.hpp>
#include <kernel/vm/phys.hpp>

namespace kernel::syscall {

namespace {

struct Child_resources {
    vm::Address_space as{};
    vm::Phys_addr trap{};
    lib::u64 mapped = 0;
};

struct Held_frames {
    lib::u64 head = 0;
};

struct Copy_budget {
    vm::Phys_addr frames[5]{};
    lib::usize held = 0;
};

[[nodiscard]] bool lifecycle_check(bool ok, const char* label) noexcept
{
    lib::kprintf("[v15] lifecycle %s: %s\n", ok ? "PASS" : "FAIL", label);
    return ok;
}

void free_child_resources(Child_resources& r) noexcept
{
    proc::free_user_pages(r.as);
    if (r.trap.raw != 0) { vm::free_frame_run(r.trap, proc::Trap_stack_pages); }
    r.trap = vm::Phys_addr{};
}

/* 根表、中间表、用户叶帧和 trap 栈都来自内核实际帧池。 */
[[nodiscard]] bool make_child_resources(Child_resources& r) noexcept
{
    const auto as = vm::create_user_address_space();
    if (!as.has_value()) { return false; }
    r.as = as.value();
    const auto mapped = vm::mmap_anon(r.as, 2 * vm::PAGE_SIZE);
    if (!mapped.has_value()) { proc::free_user_pages(r.as); return false; }
    r.mapped = mapped.value();
    const auto trap = vm::alloc_frame_run(proc::Trap_stack_pages);
    if (!trap.has_value()) { proc::free_user_pages(r.as); return false; }
    r.trap = trap.value();
    return true;
}

/* 只登记一个从未调度的父进程；其地址空间和 trap 栈为空，不需要伪造硬件访问。 */
[[nodiscard]] proc::Pid lifecycle_parent() noexcept
{
    return proc::create_root(vm::Address_space{}, 0, 0, 0, 0, cap::boot_space());
}

cap::Space& seed_with_three_slots() noexcept
{
    static cap::Space seed{};
    seed.clear();
    for (lib::usize i = 0; i < cap::Slot_count - 3; ++i) {
        if (!seed.create<proc::Process_obj>(1).has_value()) { break; }
    }
    return seed;
}

/* create_child 返回失败前不得消费借入的地址空间和 trap 栈。 */
[[nodiscard]] bool rejected_child_keeps_resources(proc::Pid parent) noexcept
{
    const lib::usize before = vm::frames_free();
    Child_resources r{};
    if (!make_child_resources(r)) { return lifecycle_check(false, "resource setup"); }
    const lib::usize owned = vm::frames_free();
    const lib::usize caps = proc::live_slots(parent);
    const auto child = proc::create_child(parent, r.as, 0, 0, 0, r.trap.raw);
    const bool kept = vm::frames_free() == owned;
    bool ok = lifecycle_check(child == proc::No_pid, "create rejects unavailable authority");
    ok = lifecycle_check(kept, "failed create preserves caller-owned frames") && ok;
    ok = lifecycle_check(vm::is_mapped(r.as, r.mapped), "failed create preserves first user page") && ok;
    ok = lifecycle_check(vm::is_mapped(r.as, r.mapped + vm::PAGE_SIZE), "failed create preserves second user page") && ok;
    ok = lifecycle_check(!proc::has_children(parent), "failed create leaves no child record") && ok;
    ok = lifecycle_check(proc::live_slots(parent) == caps, "failed create preserves parent capabilities") && ok;
    if (child != proc::No_pid) { proc::abandon(child); }
    else if (kept) { free_child_resources(r); }
    ok = lifecycle_check(vm::frames_free() == before, "caller cleanup restores frame baseline") && ok;
    return ok;
}

[[nodiscard]] bool full_parent_rejects_child() noexcept
{
    const auto parent = lifecycle_parent();
    if (parent == proc::No_pid) { return lifecycle_check(false, "parent setup"); }
    auto& sp = proc::space_of(parent);
    for (lib::usize i = 0; i < cap::Slot_count; ++i) {
        const auto filler = sp.create<proc::Process_obj>(parent);
        if (!filler.has_value()) { break; }
    }
    bool ok = lifecycle_check(sp.live_count() == cap::Slot_count, "parent capability space is full");
    ok = rejected_child_keeps_resources(parent) && ok;
    proc::abandon(parent);
    return ok;
}

[[nodiscard]] bool reap_restores_parent_capability() noexcept
{
    const lib::usize before = vm::frames_free();
    const auto parent = lifecycle_parent();
    if (parent == proc::No_pid) { return lifecycle_check(false, "reap parent setup"); }
    const lib::usize caps = proc::live_slots(parent);
    Child_resources r{};
    if (!make_child_resources(r)) { proc::abandon(parent); return lifecycle_check(false, "reap resource setup"); }
    const auto child = proc::create_child(parent, r.as, 0, 0, 0, r.trap.raw);
    if (child == proc::No_pid) {
        free_child_resources(r);
        proc::abandon(parent);
        return lifecycle_check(false, "reap child setup");
    }
    bool ok = lifecycle_check(proc::live_slots(parent) == caps + 1, "successful create grants one parent capability");
    proc::mark_zombie(child, 0);
    proc::reap(child);
    ok = lifecycle_check(proc::live_slots(parent) == caps, "reap releases parent capability") && ok;
    ok = lifecycle_check(!proc::get(child).has_value(), "reap removes child record") && ok;
    ok = lifecycle_check(vm::frames_free() == before, "reap restores all child frames") && ok;
    proc::abandon(parent);
    return ok;
}

/* 段首保存下一段物理地址和本段帧数；无需大数组或生产分配失败开关。 */
[[nodiscard]] bool hold_all_but(lib::usize keep, Held_frames& held) noexcept
{
    const lib::usize free = vm::frames_free();
    if (free < keep) { return false; }
    lib::usize remaining = free - keep;
    while (remaining > 0) {
        lib::usize count = remaining;
        auto run = vm::alloc_frame_run(count);
        while (!run.has_value() && count > 1) {
            count /= 2;
            run = vm::alloc_frame_run(count);
        }
        if (!run.has_value()) { return false; }
        const lib::u64 va = vm::direct_kva(run.value().raw);
        arch::store_u64(va, held.head);
        arch::store_u64(va + 8, count);
        held.head = run.value().raw;
        remaining -= count;
    }
    return vm::frames_free() == keep;
}

void release_held_frames(Held_frames& held) noexcept
{
    while (held.head != 0) {
        const vm::Phys_addr base{ held.head };
        const lib::u64 va = vm::direct_kva(base.raw);
        held.head = arch::load_u64(va);
        const auto count = static_cast<lib::usize>(arch::load_u64(va + 8));
        vm::free_frame_run(base, count);
    }
}

[[nodiscard]] bool take_copy_budget(Copy_budget& budget) noexcept
{
    while (budget.held < 5) {
        const auto frame = vm::alloc_frame();
        if (!frame.has_value()) { return false; }
        budget.frames[budget.held++] = frame.value();
    }
    return true;
}

void release_copy_frame(Copy_budget& budget) noexcept
{
    if (budget.held == 0) { return; }
    vm::free_frame(budget.frames[--budget.held]);
}

/* 物理直映射观察数据，避免为了测试另装 satp 或伪造页表函数。 */
[[nodiscard]] bool copy_pattern(vm::Address_space const& as, lib::u64 va, bool seed) noexcept
{
    const auto first = vm::pte_at(as, va);
    const auto second = vm::pte_at(as, va + vm::PAGE_SIZE);
    if (!first.has_value() || !second.has_value()) { return false; }
    const lib::u64 a = vm::direct_kva(arch::pte_pa(first.value()));
    const lib::u64 b = vm::direct_kva(arch::pte_pa(second.value()));
    constexpr lib::u64 one = 0x0123'4567'89AB'CDEFull;
    constexpr lib::u64 two = 0xFEDC'BA98'7654'3210ull;
    if (seed) { arch::store_u64(a, one); arch::store_u64(b, two); }
    return arch::load_u64(a) == one && arch::load_u64(b) == two;
}

[[nodiscard]] bool copy_with_budget(Child_resources const& source, lib::usize budget) noexcept
{
    lib::kprintf("[v15] lifecycle copy frame budget=%u\n", static_cast<unsigned long>(budget));
    auto copy = proc::copy_user_pages(source.as);
    bool ok = lifecycle_check(copy.has_value() == (budget == 5), "copy outcome matches available frames");
    if (copy.has_value()) {
        ok = lifecycle_check(copy_pattern(copy.value(), source.mapped, false), "successful copy preserves both page contents") && ok;
        const auto old_pte = vm::pte_at(source.as, source.mapped);
        const auto new_pte = vm::pte_at(copy.value(), source.mapped);
        constexpr lib::u64 access = arch::PteRead | arch::PteWrite | arch::PteExecute | arch::PteUser;
        ok = lifecycle_check(old_pte.has_value() && new_pte.has_value() &&
                              (old_pte.value() & access) == (new_pte.value() & access),
                              "successful copy preserves page permissions") && ok;
        proc::free_user_pages(copy.value());
    } else {
        ok = lifecycle_check(copy.error() == vm::Map_err::No_frame, "copy failure reports No_frame") && ok;
    }
    ok = lifecycle_check(vm::frames_free() == budget, "copy restores allocation budget") && ok;
    ok = lifecycle_check(copy_pattern(source.as, source.mapped, false), "source mappings and contents survive copy") && ok;
    return ok;
}

/* 两个相邻用户页需要根表、两级中间表和两个叶帧；五帧是成功正对照。 */
[[nodiscard]] bool copy_failure_returns_frames() noexcept
{
    const lib::usize before = vm::frames_free();
    Child_resources source{};
    if (!make_child_resources(source)) { return lifecycle_check(false, "copy source setup"); }
    bool ok = lifecycle_check(copy_pattern(source.as, source.mapped, true), "source pattern setup");
    const auto execute_only = vm::protect(source.as, source.mapped, vm::PAGE_SIZE,
                                         vm::Map_flags{ false, false, true, true });
    ok = lifecycle_check(execute_only.has_value(), "execute-only source page setup") && ok;
    Held_frames held{};
    Copy_budget budget{};
    const bool reserved = hold_all_but(5, held) && take_copy_budget(budget);
    ok = lifecycle_check(reserved, "actual frame exhaustion setup") && ok;
    if (reserved) {
        ok = copy_with_budget(source, 0) && ok;
        for (lib::usize available = 1; available <= 5; ++available) {
            release_copy_frame(budget);
            ok = copy_with_budget(source, available) && ok;
        }
    }
    while (budget.held > 0) { release_copy_frame(budget); }
    release_held_frames(held);
    free_child_resources(source);
    ok = lifecycle_check(vm::frames_free() == before, "exhaustion probes restore complete frame baseline") && ok;
    return ok;
}

} // namespace

bool verify_console_grant_lifecycle() noexcept
{
    const auto before = vm::frames_free();
    Child_resources r{};
    if (!make_child_resources(r)) { return false; }
    auto& seed = seed_with_three_slots();
    const auto owned = vm::frames_free();
    const auto pid = proc::create_root(r.as, 0, 0, 0, r.trap.raw, seed);
    if (pid != proc::No_pid) { proc::abandon(pid); return false; }
    if (vm::frames_free() != owned || !vm::is_mapped(r.as, r.mapped)) { return false; }
    const bool seed_unchanged = seed.live_count() == cap::Slot_count - 3;
    seed.clear();
    const auto retry = proc::create_root(r.as, 0, 0, 0, r.trap.raw, seed);
    if (retry == proc::No_pid) { free_child_resources(r); return false; }
    const auto stdin = proc::fd_get(retry, 0);
    const auto stderr = proc::fd_get(retry, 2);
    const bool published = stdin.has_value() && stdin.value().used
                        && stderr.has_value() && stderr.value().used;
    proc::abandon(retry);
    return seed_unchanged && published && vm::frames_free() == before;
}

[[nodiscard]] bool verify_clone_lifecycle() noexcept
{
    const lib::usize before = vm::frames_free();
    const bool full = full_parent_rejects_child();
    const auto invalid = static_cast<proc::Pid>(proc::Max_procs + 1);
    const bool missing = rejected_child_keeps_resources(invalid);
    const bool reaped = reap_restores_parent_capability();
    const bool copied = copy_failure_returns_frames();
    const bool clean = lifecycle_check(vm::frames_free() == before, "all probes restore frame baseline");
    return full && missing && reaped && copied && clean;
}

bool verify_foreground_lifecycle() noexcept
{
    using proc::No_pid;
    const auto parent = proc::create_root({}, 0, 0, 0, 0, cap::boot_space(), proc::Root_terminal::Controlling);
    if (parent == No_pid) { return false; }
    const auto leader = proc::create_child(parent, {}, 0, 0, 0, 0);
    const auto member = proc::create_child(parent, {}, 0, 0, 0, 0);
    const bool joined = proc::set_group(parent, leader, leader) == proc::Group_error::None
        && proc::set_group(parent, member, leader) == proc::Group_error::None
        && proc::set_terminal_group(parent, leader);
    proc::abandon(leader);
    const auto outsider = proc::create_child(parent, {}, 0, 0, 0, 0);
    const bool held = outsider != No_pid && outsider != leader && proc::terminal_group() == leader;
    proc::interrupt_terminal_group();
    const bool scoped = proc::has_interrupting_signal(member) && !proc::has_interrupting_signal(parent)
        && !proc::has_interrupting_signal(outsider);
    proc::abandon(member);
    const bool detached = proc::terminal_group() == No_pid;
    proc::abandon(outsider);
    proc::abandon(parent);
    return joined && held && scoped && detached;
}

} // namespace kernel::syscall
