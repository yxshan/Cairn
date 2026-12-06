/**
 * @brief 引导期的组合根：按顺序装上陷阱向量与钩子，然后逐个跑验收检查。
 *
 * 这个文件是"内核启动"这件事的唯一装配处：先建钩子与证据通道，再按里程碑
 * 逐项自检，全部通过才打印 "零点达成" 那一行并停机。检查顺序就是依赖顺序，
 * 不是可随意调整的清单：页表、地址空间核心、物理帧、能力表、映射、时钟、
 * 调度、通道、块设备、文件系统、用户态、进程。
 *
 * @resp    装配陷阱向量与三处钩子（系统调用、U 态故障、执行体切换）；建立控制台与
 *          停机两个证据通道；提供 12 项开机自检，每项的判据对应标准里的一条验收条款。
 * @nonresp 各项能力的实现（页表、帧池、能力表、调度、文件系统等都由各自模块负责）。
 *          这里只调用并断言，不修正它们的内部状态。
 * @onfail  自检失败一律 `lib::panic`（带一条说清是哪一项失败的理由）——
 *          启动期没有"降级运行"这回事，半坏的内核比停机更危险。
 * @irq     只在启动路径（单 hart、中断未开）里调用；打开时钟中断只发生在调度自检内部，
 *          且在该项结束前关掉。
 * @see ADR-0017
 */

#include <kernel/arch/console.hpp>
#include <kernel/arch/csr.hpp>
#include <kernel/arch/layout.hpp>
#include <kernel/arch/riscv64/pte.hpp>
#include <kernel/arch/sbi.hpp>
#include <kernel/arch/timer.hpp>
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
#include <kernel/dev/console.hpp>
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

void report_console_panic() noexcept
{
    on_panic();
    // 日常终端关闭例行诊断，panic 原因仍须在结构化记录之后输出。
    lib::set_console_sink(&arch::console_putc);
}

} // namespace

void install_effects() noexcept
{
    lib::set_console_sink(CAIRN_KERNEL_LOG == 1 ? &arch::console_putc : nullptr);
    lib::set_halt_sink(&arch::halt);
    //  崩溃路径的机器可读出口（L2）：panic 时先落地 panic_rec 并走 emerg_wr，
    // 再走控制台。由组合根绑定两个出口，lib 因此不认识 dev 与 arch。
    lib::set_panic_sink(&report_console_panic);

    //  结构化事件通道（L3）：探测 virtio-serial 的 emerg_wr 出口，并立刻记一条引导事件。
    // b 位记探测结果 —— 设备不在场时事件仍然进环形缓冲，只是不会流出内核。
    const bool emerg = dev::trace::init();
    dev::trace::event(dev::Trace_id::Boot, 1, emerg ? 1u : 0u);
}
//  打印地址一律用 `0x%x` + `u64`，不用 `%p` ——
// 那需要把整数 reinterpret_cast 成 void*，而类型转换只许出现在 `arch`。
// @see ADR-0015
// `tools/gates.py` 会检查这一条。
void print_hex(const char* label, u64 v) noexcept
{
    lib::kprintf("[m0] %s = 0x%x\n", label, v);
}
//  忙等 `n` × 100 µs。参数单位写进名字与注释里 —— 初版在这里算错了一个数量级：
// `burn(5)` 只忙等 0.5 ms 而不是 50 ms，短于 10 ms 的时钟周期，因此抢占永远不发生，
// 而现象只是"ticks=0"（看起来像时钟坏了）。
void burn(lib::u64 hundred_us) noexcept
{
    const lib::u64 ticks_to_wait = hundred_us * 1000;   // 10 MHz 则 100 µs = 1000 tick
    const lib::u64 until = arch::read_time() + ticks_to_wait;
    while (arch::read_time() < until) { }
}

/* 组合根的前半段：装效果、换成真正的 trap 向量、注册三个钩子、报 SBI 版本。
 *
 * 顺序有含义：`boot.S` 里那个无栈的 trap 向量只能报错停机，必须在打开任何中断之前
 * 换成真的那个；三个钩子必须在任何自检之前注册好（自检本身会产生陷入）。 */
static void channel_changed(lib::usize channel) noexcept
{
    sched::notify({sched::Wait_kind::Channel, channel});
}

static void process_changed(proc::Pid pid) noexcept
{
    if (proc::has_interrupting_signal(pid)) { sched::interrupt(proc::entity_of(pid)); }
    const auto p = proc::get(pid);
    if (p.has_value() && p.value().state == proc::State::Zombie) {
        sched::notify({sched::Wait_kind::Process, pid});
        sched::notify({sched::Wait_kind::Io, 0}); // 活端点扫描不再计入僵尸。
    }
}

static void boot_install_kernel_hooks() noexcept
{
    install_effects();

    arch::install_trap_vector();

    //  系统调用的入口：`arch` 定义钩子，本模块（组合根）注册。
    // @see ADR-0017
    if (!arch::register_ecall_hook(&syscall::on_user_ecall)) { lib::panic("ecall hook busy"); }
    /* U 态无法处理的异常就杀掉该进程，不 panic 内核。见 `syscall::on_user_fault`。 */
    if (!arch::register_fault_hook(&syscall::on_user_fault)) { lib::panic("fault hook busy"); }
    if (!sched::register_switch_hook(&syscall::switch_to_process)) { lib::panic("switch hook busy"); }

    if (!sched::register_wait_hooks(&arch::read_time, &arch::wait_with_interrupts)) {
        lib::panic("wait hooks busy");
    }

    if (!ipc::register_change_hook(&channel_changed) || !proc::register_event_hook(&process_changed)) {
        lib::panic("event hooks busy");
    }
    lib::puts("\n[m0] v1 kernel: boot ok\n");
    print_hex("sbi spec", static_cast<u64>(arch::sbi_call(0x10, 0).value));
}

/* 自检分组一：平台与核心（更高半区、PTE 与 C++ 定义一致、vm/lib 纯核心、帧分配、能力表、Sstc）。
 * 这一组最靠前，是因为后面的组依赖它们：地址空间要先有物理帧可用、能力表要先能装东西。 */
static void run_selftests_platform() noexcept
{
    if (!verify_higher_half())       { lib::panic("higher-half not in effect (ADR-0011)"); }
    lib::puts("[m0] higher-half OK\n");

    if (!verify_pte_asm_agreement()) { lib::panic("asm-built PTE disagrees with arch/riscv64/pte.hpp"); }
    lib::puts("[m0] pte asm<->cpp agreement OK\n");

    if (!verify_vm_core())           { lib::panic("vm core produced a wrong result"); }
    lib::puts("[m0] vm core OK\n");

    if (!verify_lib())               { lib::panic("lib core produced a wrong result"); }
    lib::puts("[m0] lib core OK\n");

    if (!verify_phys())              { lib::panic("frame allocator produced a wrong result (V2)"); }
    lib::puts("[m0] phys frames OK\n");

    if (!verify_elf_type())          { lib::panic("ELF e_type not checked (only ET_EXEC is loadable)"); }
    if (!verify_cap())               { lib::panic("capability table produced a wrong result (V3)"); }
    lib::puts("[m0] cap table OK\n");

    if (!verify_sstc())              { lib::panic("stimecmp not writable from S-mode (Sstc)"); }
    lib::puts("[m0] sstc OK\n");
}

/* 自检分组二：映射、时钟、调度（直射、页表生效、定时器、两级调度交替）。 */
static void run_selftests_memory() noexcept
{
    if (!verify_direct_map_full())   { lib::panic("direct map does not cover all of RAM"); }
    lib::puts("[m0] direct map OK\n");

    if (!verify_vm_mapping())        { lib::panic("page table mapping not effective (V4)"); }
    lib::puts("[m0] vm map OK\n");

    if (!verify_timer())             { lib::panic("timer interrupt did not tick (V5)"); }
    lib::puts("[m0] timer OK\n");

    if (!verify_sched())             { lib::panic("two execution entities did not alternate (V6)"); }
    lib::puts("[m0] sched OK\n");
}

/* 自检分组三：通道、块设备、文件系统、用户态、进程。 */
static void run_selftests_io_proc() noexcept
{
    if (!verify_channel())           { lib::panic("channel message round trip failed (V7)"); }
    //   自检用过的通道全部回收：`g_queues` 是全局的，不回收就会占着槽位、
    // 而且通道自检的最后一项故意把队列填满，于是后续程序会拿到一个满队列的通道。
    ipc::release_all();
    lib::puts("[m0] chan OK\n");

    if (!verify_blk())               { lib::panic("virtio-blk not usable (V12)"); }
    lib::puts("[m0] blk OK\n");

    if (!verify_fs())                { lib::panic("read-only initramfs is broken (V11)"); }
    lib::puts("[m0] fs OK\n");

    if (!verify_console_grant_lifecycle()) { lib::panic("N3 console grant failed to roll back"); }
    lib::puts("[n3] grant lifecycle OK\n");
    if (!verify_foreground_lifecycle()) { lib::panic("foreground group lifecycle failed"); }
    lib::puts("[n3] foreground lifecycle OK\n");
    if (!verify_clone_lifecycle())   { lib::panic("clone resource ownership failed (N1)"); }
    lib::kprintf("[m0] N1 lifecycle OK\n");
    if (!verify_waits()) { lib::panic("wait protocol failed (N2)"); }
    if (!verify_user_mode())         { lib::panic("user-mode program did not run (V8)"); }
    lib::puts("[m0] user OK\n");

    if (!verify_processes())         { lib::panic("fork+exec test failed (V10)"); }
    lib::puts("[m0] proc OK\n");
}

[[maybe_unused]] static void run_serial_probe() noexcept
{
    if (!verify_fs()) { lib::panic("N3 probe could not mount initramfs"); }
    if (!verify_console_grant_lifecycle()) { lib::panic("N3 console grant failed to roll back"); }
    lib::puts("[n3] grant lifecycle OK\n");
    dev::console_set_input(dev::Console_input::Raw);
    const auto before = sched::wait_stats();
    const auto result = run_user_image("/bin/n3-serial", "n3-serial");
    const auto after = sched::wait_stats();
    dev::console_set_input(dev::Console_input::Disabled);
    const auto parks = after.parks - before.parks;
    const auto events = after.events - before.events;
    lib::kprintf("[n3] wait parks=%u events=%u active=%u\n",
                 parks, events, static_cast<u64>(after.active));
    if (!result.ok || result.exit_code != 0 || parks < 2 || parks != events || after.active != 0) {
        lib::panic("N3 serial probe failed");
    }
    lib::puts("[n3] serial probe OK\n");
    arch::halt();
}

[[maybe_unused]] static void mount_interactive_data() noexcept
{
    if (!dev::init()) {
        arch::console_write("[data] mount rejected: missing or multiple block devices\n");
        return;
    }
    if (const char* reason = fs::mount_data(); reason != nullptr) {
        arch::console_write("[data] mount rejected: ");
        arch::console_write(reason);
        arch::console_write("\n");
        return;
    }
    arch::console_write("[data] mounted /data\n");
}

[[maybe_unused]] static void run_interactive_shell() noexcept
{
    if (!verify_fs()) { lib::panic("shell could not mount initramfs"); }
    if constexpr (CAIRN_DATA_BOOT == 1) { mount_interactive_data(); }
    if (!arch::register_interrupt_resume_hook(&on_user_resume)) { lib::panic("user interrupt return hook busy"); }
    dev::console_set_input(dev::Console_input::Terminal);
    sched::set_preempt(true);
    const auto result = run_user_image("/bin/n3-shell", "cairn-shell", proc::Root_terminal::Controlling);
    sched::set_preempt(false);
    dev::console_set_input(dev::Console_input::Disabled);
    if (!result.ok) { lib::panic("shell could not run"); }
    lib::set_console_sink(&arch::console_putc);
    lib::kprintf("[cairn] shell exited (%u)\n", result.exit_code);
    (void)arch::sbi_call(arch::Sbi_eid_srst, 0, 0, 0);
    arch::halt();
}

static_assert(CAIRN_DATA_BOOT == 0 || (CAIRN_DATA_BOOT == 1 && CAIRN_N3_SERIAL == 2));
static_assert(CAIRN_KERNEL_LOG == 0 || CAIRN_KERNEL_LOG == 1);

extern "C" void kernel_main() noexcept
{
    boot_install_kernel_hooks();
    // 三组自检必须按这个顺序跑：先平台，再映射与时钟与调度，最后通道与块与文件系统与用户态与进程。
    // 后面的组依赖前面的子系统已经可用（例如 `verify_fs` 要块设备在、
    // `verify_user_mode` 要地址空间在），所以不要重排。
    run_selftests_platform();
    run_selftests_memory();
    if constexpr (CAIRN_N3_SERIAL == 1) { run_serial_probe(); }
    if constexpr (CAIRN_N3_SERIAL == 2) { run_interactive_shell(); }
    run_selftests_io_proc();

    const auto identity = run_user_image("/bin/n4", "n4-identity");
    lib::kprintf("n4: child status=%u\n", identity.exit_code);
    if (!identity.ok || identity.exit_code != 0) { lib::panic("file identity selftest failed"); }

    if (!verify_restricted_launch()) { lib::panic("restricted launch selftest failed"); }

    lib::puts("[m0] V0 reached. halting.\n");
    arch::halt();
}

} // namespace kernel::syscall
