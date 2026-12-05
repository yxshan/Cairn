/**
 * @brief 引导自检：用户态、进程、调度与时间。
 *
 * 从 `boot_seq.cpp` 拆出的一组自检，判据与验收记录里对应阶段的条款对应。
 * 这一组会真的跑用户程序（`run_user_image`），因此必须在文件系统与帧分配就绪之后调用。
 *
 * @resp    提供 6 项自检（用户态、进程、调度、时钟、SSTC），以及跑一个用户程序的助手。
 * @nonresp 不做任何状态的修正，也不负责启动编排。
 * @onfail  返回 false 由调用方 `lib::panic`，本文件不自行停机。
 * @see ADR-0017
 */

#include <kernel/arch/console.hpp>
#include <kernel/arch/csr.hpp>
#include <kernel/arch/layout.hpp>
#include <kernel/arch/riscv64/pte.hpp>
#include <kernel/arch/sbi.hpp>
#include <kernel/arch/timer.hpp>
#include <kernel/dev/console.hpp>
#include <kernel/arch/trap.hpp>
#include <kernel/cap/space.hpp>
#include <kernel/ipc/channel.hpp>
#include <kernel/vm/frame.hpp>
#include <kernel/lib/assert.hpp>
#include <kernel/lib/console.hpp>
#include <kernel/lib/core_bitmap.hpp>
#include <kernel/lib/core_fmt.hpp>
#include <kernel/lib/core_result.hpp>
#include <kernel/lib/core_span.hpp>
#include <kernel/dev/blk.hpp>
#include <kernel/dev/trace.hpp>
#include <kernel/fs/fs.hpp>
#include <kernel/proc/proc.hpp>
#include <kernel/sched/sched.hpp>
#include <kernel/syscall/boot_seq.hpp>
#include <kernel/vm/addr.hpp>
#include <kernel/vm/address_space.hpp>
#include <kernel/syscall/syscall.hpp>
#include <kernel/vm/elf.hpp>
#include <kernel/vm/core_vaddr.hpp>
#include <kernel/vm/phys.hpp>
#include "boot_internal.hpp"

/* 引导期页表与页表基址由 `boot.S` 建立（汇编读不到 C++ 头文件，故是硬编码的立即数）。 */
extern "C" kernel::lib::u64 boot_root_pt[512];
extern "C" kernel::lib::u64 boot_l1_boot[512];
extern "C" kernel::lib::u64 boot_l1_ram[512];

namespace kernel::syscall {

namespace {

using lib::u64;
using lib::usize;

} // namespace


/* 用户程序能跑；同一个程序后来也兼作内存系统调用的验收载体。 */
[[nodiscard]] bool verify_user_mode() noexcept
{
    const auto r = run_user_image("/memtest", "memtest");
    return r.ok && r.exit_code == 0;
}
//  ---- 进程 ----
// @see M0-13
// @see V10
// 判据：`fork`/`exec`/`wait` 与 ELF 加载，L3 是 fork+exec 测试。
[[nodiscard]] bool verify_processes() noexcept
{
    auto& sp = cap::boot_space();

    //  继承这一半（跨主体传递的另一半）—— 先立好前提：
    // 造一个只有 `Duplicate`、没有 `Transfer` 的能力。
    // （上一项验的是"`Transfer` 闸门跨主体传递"；这里验的是"继承不要求 `Transfer`"。）
    const auto dup_only = sp.create<vm::Frame, lib::only(lib::Generic::Duplicate),
                                    vm::Frame::only(vm::Frame::R::Read)>(0xABCD'0000ull);
    if (!dup_only.has_value()) { return false; }
    if (sp.has_generic(dup_only.value().id(), lib::Generic::Transfer)) {
        return false;              // 前提不成立：它居然带 Transfer，测试就没意义了
    }

    const auto r = run_user_image("/init", "init");

    const lib::usize inherited = proc::last_inherit_count();
    lib::kprintf("[m0] proc: fork inherited %u slots (dup-only cap present: %d); init exit=%u\n",
                 static_cast<unsigned long>(inherited),
                 proc::has_object(1, 0xABCD'0000ull, cap::Kind::Frame) ? 1 : 0,
                 static_cast<unsigned long>(r.exit_code));

    /* 继承确实复制了槽位 —— 若它错误地要求 `Transfer`，这里会是 0 */
    if (inherited == 0) { return false; }
    return r.ok && r.exit_code == 0;
}
void cooperative_a() noexcept
{
    for (unsigned i = 0; i < 3; ++i) {
        lib::kprintf("[m0] A%u\n", static_cast<unsigned long>(i));
        sched::yield();
    }
}
void cooperative_b() noexcept
{
    for (unsigned i = 0; i < 3; ++i) {
        lib::kprintf("[m0] B%u\n", static_cast<unsigned long>(i));
        sched::yield();
    }
}
void preemptive_a() noexcept
{
    for (unsigned i = 0; i < 2; ++i) {
        lib::kprintf("[m0] PA%u\n", static_cast<unsigned long>(i));
        burn(300);                                // 30 ms：足够被 10 ms 的时钟切 2-3 次
    }
}
void preemptive_b() noexcept
{
    for (unsigned i = 0; i < 2; ++i) {
        lib::kprintf("[m0] PB%u\n", static_cast<unsigned long>(i));
        burn(5);
    }
}
[[nodiscard]] bool verify_sched() noexcept
{
    sched::init();

    /* ---- 1.  协作式 ---- */
    if (!sched::spawn(&cooperative_a, "a").has_value()) { return false; }
    if (!sched::spawn(&cooperative_b, "b").has_value()) { return false; }
    if (sched::entity_count() != 2) { return false; }

    const bool coop_done = sched::run_all();
    const lib::u64 coop_switches = sched::switches();
    const lib::u64 coop_ticks    = sched::ticks();
    if (!coop_done) { return false; }
    /* 6 次打印、每两次之间让出一次，因此至少要有 5 次切换 */
    if (coop_switches < 5) { return false; }
    lib::kprintf("[m0] sched: cooperative ok, switches=%u\n",
                 static_cast<unsigned long>(coop_switches));

    /* ---- 2.  抢占式：打开时钟 + preempt，执行体不主动让 ---- */
    sched::set_preempt(true);
    if (!sched::spawn(&preemptive_a, "pa").has_value()) { return false; }
    if (!sched::spawn(&preemptive_b, "pb").has_value()) { return false; }

    arch::enable_timer_interrupt(100'000);        // 10 ms
    const bool pre_done = sched::run_all();
    arch::disable_timer_interrupt();

    const lib::u64 total_switches = sched::switches();
    const lib::u64 ticks_used     = sched::ticks() - coop_ticks;
    lib::kprintf("[m0] sched: preemptive ok, switches=%u (was %u), ticks=%u\n",
                 static_cast<unsigned long>(total_switches),
                 static_cast<unsigned long>(coop_switches),
                 static_cast<unsigned long>(ticks_used));

    sched::set_preempt(false);
    /* 抢占确实发生过：切换数远多于"两次 spawn 各切一次" */
    if (total_switches <= coop_switches + 2) { return false; }
    if (ticks_used == 0) { return false; }
    return pre_done;
}
//  ---- 时钟中断 ----
// @see M0-8
// @see V5
// 判据是「L2：tick 断言」—— tick 计数真的递增。
//
// 用 A8 的实证结论：`stimecmp` 直接可用（`sbi_set_timer` 用不上）。
static void tick_and_console() noexcept
{
    if (dev::console_sample()) { sched::notify({sched::Wait_kind::Console, dev::Console_object}); }
    if (dev::console_take_interrupt()) { proc::interrupt_terminal_group(); }
    sched::on_tick();
}

[[nodiscard]] bool verify_timer() noexcept
{
    if (!arch::register_timer_hook(&tick_and_console)) { return false; }

    /* 钩子表是"单一命名的所有者"，重复注册必须被拒 —— 否则谁都能悄悄替换别人。 */
    if (arch::register_timer_hook(&tick_and_console)) { return false; }

    constexpr u64 kPeriod = 100'000;              // 10 MHz 则 10 ms
    const u64 t_start = sched::ticks();
    arch::enable_timer_interrupt(kPeriod);

    /* 等 5 个 tick；有界（50 个周期的时间），不会挂死 */
    const u64 deadline = arch::read_time() + 50 * kPeriod;
    while (sched::ticks() < t_start + 5 && arch::read_time() < deadline) {
        arch::wait_for_interrupt();
    }
    arch::disable_timer_interrupt();

    const u64 t_end = sched::ticks();
    lib::kprintf("[m0] timer: ticks %u -> %u, traps=%u timer_irq=%u period=%u\n",
                 t_start, t_end, arch::trap_count(), arch::timer_irq_count(), kPeriod);

    /* tick 数必须与中断数相等 —— 不等说明有 bogus 中断，或丢了中断 */
    if (t_end != arch::timer_irq_count()) { return false; }
    if (arch::exception_count() != 0) { return false; }
    return t_end >= t_start + 5;
}
//  ---- 独立复现 Sstc 的结论 ----
// @see t9
// 那一条结论当初是用 QEMU monitor 做的；这里用完全不同的载体：
// 内核自己在 S 模式做同样的实验。
// 两条互不依赖的路径得出同一结论，才算验收。
//
// 安全性：写入的是一个遥远的将来值；又因为 `sie.STIE` 从未开启，所以不会触发时钟中断。
// 实验后立即复原。
[[nodiscard]] bool verify_sstc() noexcept
{
    constexpr u64 kProbe = 0x1234'5678'90AB'CDEFull;

    const u64 old  = arch::read_stimecmp();
    arch::write_stimecmp(kProbe);
    const u64 back = arch::read_stimecmp();
    arch::write_stimecmp(old);          // 复原

    lib::kprintf("[m0] stimecmp: wrote=0x%x read=0x%x restored=0x%x -> %s\n",
                 kProbe, back, arch::read_stimecmp(),
                 (back == kProbe) ? "MATCH" : "MISMATCH");
    return back == kProbe;
}


//  程序从 initramfs 里取 —— `/init`、`/bin/echo` 这些路径是真的路径了，
// 不再是内核里一张按名字硬编码的表。
//
// 这一段按阶段拆成四步：装载 -> 分配 trap 栈 -> 写入口帧 -> 登记进程。
// 拆的原因不是"为了短"：四个阶段的失败回收动作不同（装载阶段要还地址空间、
// 分配阶段也要还、登记失败则什么都不用还），混在一处时回收条件只能靠人记。
struct User_image {
    vm::Address_space as{};
    vm::Loaded        loaded{};
    lib::u64          stop = 0;
};

/* 第 1 步：取映像、建地址空间、装载 ELF、铺用户栈与信号蹦床。
 *
 * 失败路径必须回收半装的地址空间（O2）：`exec_into` 早已修，引导路径原先直接
 * return，把根表/页表/已映射的叶帧全漏在帧池里。 */
[[nodiscard]] lib::Optional<User_image> user_image_build(const char* path, const char* name) noexcept
{
    const auto ent = fs::open(path);
    if (!ent.has_value()) {
        lib::kprintf("[m0] %s: open(%s) FAILED err=%u\n", name, path,
                     static_cast<unsigned long>(ent.error()));
        return lib::Optional<User_image>{};
    }
    const auto img = fs::entry_span(ent.value());
    if (!img.has_value()) { return lib::Optional<User_image>{}; }

    auto as = vm::create_user_address_space();
    if (!as.has_value()) { return lib::Optional<User_image>{}; }

    const auto loaded = vm::load_elf(as.value(), img.value());
    if (!loaded.has_value()) {
        lib::kprintf("[m0] %s: ELF load FAILED err=%u\n", name,
                     static_cast<unsigned long>(loaded.error()));
        proc::free_user_pages(as.value());
        return lib::Optional<User_image>{};
    }
    lib::kprintf("[m0] %s: %s -> ELF %u bytes, entry=0x%x end=0x%x\n", name, path,
                 static_cast<unsigned long>(img.value().size()),
                 static_cast<unsigned long>(loaded.value().entry),
                 static_cast<unsigned long>(loaded.value().end));

    const auto stop = vm::map_user_stack(as.value());
    if (!stop.has_value()) { proc::free_user_pages(as.value()); return lib::Optional<User_image>{}; }   //  O2

    //  信号返回蹦床页（信号蹦床）：引导起的第一个地址空间也要有，
    // 否则它一装信号处理器就会在返回时踩进未映射地址。
    const auto tramp = vm::map_signal_trampoline(as.value());
    if (!tramp.has_value()) { proc::free_user_pages(as.value()); return lib::Optional<User_image>{}; }

    User_image out;
    out.as     = as.value();
    out.loaded = loaded.value();
    out.stop   = stop.value();
    return lib::Optional<User_image>{ out };
}

/* trap 栈与入口帧的位置。 */
struct User_frame {
    lib::u64 frame_va    = 0;
    lib::u64 tstack_raw  = 0;
};

/* 第 2 步：分配 trap 栈并清零。
 *
 * trap 栈：`Trap_stack_pages` 页连续帧，帧放在栈顶之下 `sizeof(Trap_frame)` 字节
 * （`arch_enter_user` 据此设 `sscratch`）。1 页不够 —— 见 `proc.hpp`。
 * 清零 trap 栈：入口只在 FS != Off 时保存/恢复浮点区，FS=Off 时那 272 字节
 * 会是上一个使用者的残值（防御性清零，代价 2 页）。 */
[[nodiscard]] lib::Optional<User_frame> user_frame_alloc() noexcept
{
    const auto tstack = vm::alloc_frame_run(proc::Trap_stack_pages);
    if (!tstack.has_value()) { return lib::Optional<User_frame>{}; }
    for (lib::usize i = 0; i < proc::Trap_stack_pages; ++i) {
        arch::zero_page_pa(tstack.value().raw + i * vm::PAGE_SIZE);
    }
    User_frame f;
    f.frame_va   = proc::trap_stack_top(tstack.value()) - sizeof(arch::Trap_frame);
    f.tstack_raw = tstack.value().raw;
    return lib::Optional<User_frame>{ f };
}

/* 第 3 步：把入口上下文写进 trap 帧。
 *
 * `sstatus_user` 显式带 FS = Dirty(3)（参见 ADR-0020）。不这么写就得依赖
 * "boot.S 置的 FS 会沿 sstatus 传播到这里"这个隐式链条；而 U 态一旦 FS=Off，
 * 用户的第一条 FP 指令就是非法指令（busybox 是硬浮点）。
 *
 * 入口寄存器要明确置 0，不能靠物理帧"碰巧是干净的"。
 * 最容易漏的地方（也是浮点上下文那条 ADR 的第三处）：FP 区必须显式清零。
 * `vm::alloc_frame_run` 从不清零它拿到的帧（`src/vm/phys.cpp:35-47`），
 * 所以不清的话，引导起的第一个进程读到的是上一个使用者（可能是页表、可能是
 * 内核栈）留在那 272 字节里的残值。`boot_seq` 的既有纪律就是"入口寄存器明确置 0"，
 * FP 区同理 —— 而且 `exec_into`（POSIX：execve 重置 FP）也遵守同一条。 */
void user_frame_fill(lib::u64 frame_va, lib::u64 stop, lib::u64 entry) noexcept
{
    // SPP=0，SPIE=1，FS=Dirty
    const u64 sstatus_user = ((arch::read_sstatus() & ~(1ull << 8)) | (1ull << 5))
                             | (3ull << 13);
    arch::store_u64(frame_va + 16,  stop);
    arch::store_u64(frame_va + 256, entry);
    arch::store_u64(frame_va + 264, sstatus_user);
    // `a0 = 0`（不传参数）、`a1`/`a2` = 0、`x[0]` 恒 0。
    arch::store_u64(frame_va + 0,  0);
    arch::store_u64(frame_va + 80, 0);
    arch::store_u64(frame_va + 88, 0);
    arch::store_u64(frame_va + 96, 0);
    for (lib::u64 off = 272; off < 544; off += 8) {
        arch::store_u64(frame_va + off, 0);
    }
}

/* 第 4 步：登记成进程（能力空间以引导空间为种子），并为它铸造根目录能力（7 个权利全给）。
 * 子进程走能力继承，拿到的是逐字镜像的槽位与代数，所以 `openat` 直接
 * 凭快照里的 `root_dir_cap` 检查权利，不需要另一张查找表。 */
[[nodiscard]] proc::Pid user_process_create(const User_image& img, const User_frame& fr,
                                           proc::Root_terminal terminal) noexcept
{
    const auto pid = proc::create_root(img.as, img.loaded.entry, img.stop,
                                       fr.frame_va, fr.tstack_raw, cap::boot_space(), terminal);
    if (pid == proc::No_pid) { return proc::No_pid; }

    auto& sp = proc::space_of(pid);
    const auto rc = sp.create<fs::Dir_obj, lib::GAll, fs::Dir_obj::full()>(0ull);
    if (!rc.has_value()) { return pid; }
    const auto snap = proc::get(pid);
    if (!snap.has_value()) { return pid; }
    auto ns = snap.value();
    ns.root_dir_cap = rc.value().id();
    proc::update(pid, ns);
    return pid;
}

[[nodiscard]] User_run run_user_image(const char* path, const char* name, proc::Root_terminal terminal) noexcept
{
    User_run out{};

    // 非 const：失败路径上的 `free_user_pages` 要改页表。
    auto img = user_image_build(path, name);
    if (!img.has_value()) { return out; }

    const auto fr = user_frame_alloc();
    if (!fr.has_value()) { proc::free_user_pages(img.value().as); return out; }   //  O2

    user_frame_fill(fr.value().frame_va, img.value().stop, img.value().loaded.entry);

    const proc::Pid pid = user_process_create(img.value(), fr.value(), terminal);
    if (pid == proc::No_pid) {
        proc::free_user_pages(img.value().as);
        vm::free_frame_run(vm::Phys_addr{fr.value().tstack_raw}, proc::Trap_stack_pages);
        return out;
    }

    const auto task = sched::spawn(&user_entry_fn, name);
    if (!task.has_value()) { proc::abandon(pid); return out; }
    proc::bind(task.value(), pid);

    out.initial_slots = proc::live_slots(pid);
    arch::arm_timer_interrupt(100'000); // 10 ms：用户态与 idle 的等待时钟。
    out.ok = sched::run_all();
    out.ok = out.ok && sched::wait_stats().active == 0;
    arch::disable_timer_interrupt();

    vm::uninstall_user_space();
    const auto fin = proc::get(pid);
    out.exit_code = fin.has_value() ? fin.value().exit_code : 0;
    lib::kprintf("[m0] %s: pid=%u exit=%u\n", name,
                 static_cast<unsigned long>(pid), static_cast<unsigned long>(out.exit_code));
    out.exit_slots = proc::live_slots(pid);
    proc::reap(pid);                       // 释放用户页、trap 栈
    return out;
}

namespace {

struct Launch_resources {
    lib::usize frames;
    lib::usize processes = 0;
    lib::usize slots = 0;
    lib::usize ofds;
    lib::usize entities;

    bool operator==(const Launch_resources&) const noexcept = default;
};

[[nodiscard]] Launch_resources launch_resources(const char* label) noexcept
{
    Launch_resources res{vm::frames_free(), 0, 0, proc::ofds_in_use(), sched::entities_in_use()};
    for (proc::Pid pid = 1; pid <= proc::Max_procs; ++pid) {
        if (proc::get(pid).has_value()) { ++res.processes; }
        res.slots += proc::live_slots(pid);
    }
    lib::kprintf("n6: resources %s frames=%u procs=%u slots=%u ofds=%u entities=%u\n", label,
                 static_cast<unsigned long>(res.frames), static_cast<unsigned long>(res.processes),
                 static_cast<unsigned long>(res.slots), static_cast<unsigned long>(res.ofds),
                 static_cast<unsigned long>(res.entities));
    return res;
}

// 留一个不对应用户进程的执行体，使调度容量先于进程容量耗尽。
// 如先被调度，它让出一次，留到用户探针开始等待子进程后才退出。
void occupy_launch_slot() noexcept { sched::yield(); }

} // namespace

bool verify_restricted_launch() noexcept
{
    const auto before = launch_resources("before");
    if (!sched::spawn(&occupy_launch_slot, "launch-slot").has_value()) { return false; }
    const auto launch = run_user_image("/bin/n6", "n6-launch");
    const auto after = launch_resources("after");
    // 根探针退出会关闭它原先的三个 console fd，其余起始槽位应保持原数量。
    const bool slots_ok = launch.exit_slots + 3 == launch.initial_slots;
    lib::kprintf("n6: parent slots initial=%u exit=%u\n",
                 static_cast<unsigned long>(launch.initial_slots),
                 static_cast<unsigned long>(launch.exit_slots));
    lib::kprintf("n6: child status=%u\n", launch.exit_code);
    if (!launch.ok || launch.exit_code != 0 || !slots_ok || !(before == after)) { return false; }
    lib::puts("n6: resource accounting OK\n");
    return true;
}

} // namespace kernel::syscall
