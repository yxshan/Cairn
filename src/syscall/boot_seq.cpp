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

/* 引导期页表与页表基址由 `boot.S` 建立（汇编读不到 C++ 头文件，故是硬编码的立即数）。 */
extern "C" kernel::lib::u64 boot_root_pt[512];
extern "C" kernel::lib::u64 boot_l1_boot[512];
extern "C" kernel::lib::u64 boot_l1_ram[512];

namespace kernel::syscall {

namespace {

using lib::u64;
using lib::usize;
using vm::Phys_addr;

void install_effects() noexcept
{
    lib::set_console_sink(&arch::console_putc);
    lib::set_halt_sink(&arch::halt);
    //  崩溃路径的机器可读出口（L2）：panic 时先落地 panic_rec 并走 emerg_wr，
    // 再走控制台。装的是组合根的 on_panic，lib 因此不认识 dev 与 arch。
    lib::set_panic_sink(&on_panic);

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

/* ---- M0-2：higher-half 真的生效 ---- */
[[nodiscard]] bool verify_higher_half() noexcept
{
    const u64 pc    = arch::current_pc();
    const u64 satp  = arch::read_satp();
    const u64 stvec = arch::read_stvec();

    print_hex("pc", pc);
    print_hex("satp", satp);
    print_hex("stvec", stvec);

    return pc >= vm::USER_LIMIT
        && (satp >> 60) == arch::Sv39_mode
        && stvec >= vm::USER_LIMIT
        && boot_root_pt[2] == 0        // 低地址恒等映射已卸
        && boot_root_pt[386] != 0;     // 直映射已建
}

/* ---- M0-4：汇编建出的 PTE 与 C++ 算出的值必须逐一相等 ---- */
[[nodiscard]] bool verify_pte_asm_agreement() noexcept
{
    const u64 want_mmio = arch::make_leaf_pte(0, arch::PteKernelRw);
    const u64 want_boot = arch::make_leaf_pte(vm::KERNEL_LMA, arch::PteKernelRwx);
    const u64 want_ram0 = arch::make_leaf_pte(vm::RAM_BASE, arch::PteKernelRwx);

    lib::kprintf("[m0] pte root[256]: asm=0x%x cpp=0x%x\n", boot_root_pt[256], want_mmio);
    lib::kprintf("[m0] pte l1_boot[1]: asm=0x%x cpp=0x%x\n", boot_l1_boot[1], want_boot);
    lib::kprintf("[m0] pte l1_ram[0]: asm=0x%x cpp=0x%x\n", boot_l1_ram[0], want_ram0);

    return boot_root_pt[256] == want_mmio
        && boot_l1_boot[1]   == want_boot
        && boot_l1_ram[0]    == want_ram0
        && !arch::pte_is_leaf(boot_root_pt[386])     // 非叶不得带 R/W/X
        && arch::pte_is_valid(boot_root_pt[386])
        && !arch::pte_is_user(boot_root_pt[256])     // 内核映射不得 U=1
        && !arch::pte_is_user(boot_l1_ram[0]);
}

/* ---- M0-4：`vm` 的地址分解 ---- */
[[nodiscard]] bool verify_vm_core() noexcept
{
    const auto d = vm::decompose(vm::KERNEL_VMA);
    lib::kprintf("[m0] decompose(KERNEL_VMA) = vpn2=%u vpn1=%u vpn0=%u off=%u\n",
                 static_cast<unsigned long>(d.vpn2), static_cast<unsigned long>(d.vpn1),
                 static_cast<unsigned long>(d.vpn0), static_cast<unsigned long>(d.offset));

    return d.vpn2 == 386 && d.vpn1 == 1 && d.vpn0 == 0 && d.offset == 0
        && vm::compose(d) == vm::KERNEL_VMA
        && vm::is_canonical(0xFFFF'FFE0'8020'0000ull)
        && !vm::is_canonical(0x0000'0040'0000'0000ull)
        && vm::in_user_window(0x1000)
        && !vm::in_user_window(vm::mmio_kva(vm::PLIC_PA));
}

/* ---- M0-3/M0-4：`lib` 的纯核心 ---- */
[[nodiscard]] bool verify_lib() noexcept
{
    char buf[24]{};
    const auto r = lib::to_dec(lib::Span<char>{ buf, sizeof(buf) }, 1'234'567);
    const bool fmt_ok = (r.written == 7) && (buf[0] == '1') && (buf[6] == '7') && !r.truncated;
    lib::kprintf("[m0] lib::to_dec(1234567) -> %s (%u 位)\n",
                 fmt_ok ? "ok" : "WRONG", static_cast<unsigned long>(r.written));

    const auto rr = lib::Result<int, int>{ lib::unexpected(7) }
                        .transform([](int v) noexcept { return v * 2; });
    lib::Bitmap<4096> bm{};
    return fmt_ok && !rr.has_value() && (rr.error() == 7)
        && bm.count_clear() == 4096
        && bm.take_run(3).has_value()
        && bm.take_run(1).value() == 3;
}

/* 保留帧数 = 从 RAM_BASE 到 kernel_end 的整帧数（向上取整）。 */
[[nodiscard]] constexpr usize reserved_frames_up_to(Phys_addr end) noexcept
{
    return static_cast<usize>((vm::align_up_page(end.raw) - vm::RAM_BASE) / vm::PAGE_SIZE);
}

//  ---- 直映射必须覆盖整个 RAM ----
// @see M0-12
//
// 这条检查是 M0-12 那次调试逼出来的：把内存从 128 MiB 改成 512 MiB 时，
// `boot.S` 的直映射只建了 128 MiB（写死的 64 个 2 MiB 大页）没跟着改，
// 症状是"访问直映射里超过 128 MiB 的部分触发存储页错误" ——
// 而 `stval` 是个看着完全正常的直映射地址，从现象根本推不回"这张表少了一半"。
//
// 往 RAM 的最后一个字写一个模式再读回来：只要直映射短了一点点，这里就会炸。
[[nodiscard]] bool verify_direct_map_full() noexcept
{
    constexpr u64 kPat = 0x5A5A'A5A5'DEAD'BEEFull;
    const u64 last_pa = vm::RAM_BASE + vm::RAM_SIZE - 8;
    const u64 last_va = vm::direct_kva(last_pa);

    arch::store_u64(last_va, kPat);
    const u64 back = arch::load_u64(last_va);
    lib::kprintf("[m0] direct map: RAM 最后一个字 (pa=0x%x, va=0x%x) -> %s\n",
                 static_cast<unsigned long>(last_pa),
                 static_cast<unsigned long>(last_va),
                 (back == kPat) ? "MATCH" : "MISMATCH");
    return back == kPat;
}

//  ---- 块设备与持久化 ----
// @see M0-15
// @see V12
// 判据：`virtio-blk + 持久化`，L3 是"重启后数据仍在"。
//
// 内核侧只做三步：装载超块、打印这是第几次开机、把计数器加一写回。
// 跨重启的判据由 Makefile 的两趟 QEMU 运行完成（同一块磁盘镜像）——
// 单次运行证明不了持久化。
[[nodiscard]] bool verify_blk() noexcept
{
    if (!dev::init()) {
        lib::kprintf("[m0] blk: 没找到 virtio-blk（探测过 %u 个 virtio-mmio 槽位）\n",
                     static_cast<unsigned long>(dev::probe_count()));
        return false;
    }
    lib::kprintf("[m0] blk: 探测到 %u 个 virtio-mmio 槽位；容量 %u 扇区（%u KiB）\n",
                 static_cast<unsigned long>(dev::probe_count()),
                 static_cast<unsigned long>(dev::capacity_sectors()),
                 static_cast<unsigned long>(dev::capacity_sectors() / 2));

    dev::Superblock sb{};
    const auto loaded = dev::load_super();
    if (loaded.has_value()) {
        sb = loaded.value();
        lib::kprintf("[m0] blk: 超块有效，**这是第 %u 次开机**\n",
                     static_cast<unsigned long>(sb.boot_count));
    } else {
        sb.magic = dev::Super_magic;
        sb.version = dev::Super_version;
        sb.boot_count = 0;
        lib::kprintf("[m0] blk: 超块无效 —— 当作全新磁盘\n");
    }

    sb.boot_count += 1;
    sb.checksum = dev::super_checksum(sb);
    if (!dev::store_super(sb).has_value()) { return false; }
    lib::kprintf("[m0] blk: 已写回；下次开机应当是第 %u 次\n",
                 static_cast<unsigned long>(sb.boot_count));
    return true;
}

//  ---- 只读 initramfs ----
// @see M0-14
// @see V11
// 判据：`VFS + 只读 initramfs`，L3 是 open/read/close。
// 内核侧的检查在这里；端到端的那一半在用户程序 `init` 里（它真的 open/read/close）。
[[nodiscard]] bool verify_fs() noexcept
{
    fs::mount(lib::Span<const lib::u8>{ arch::initramfs_begin(), arch::initramfs_size() });
    //  归档是内嵌的、不可写；可写的那一层是 RAM 覆盖层。每次挂载都把它清空，
    // 免得上一轮留下的条目漏到这一轮（同一个启动里可能跑多个用户镜像）。
    fs::overlay_reset();

    lib::kprintf("[m0] fs: initramfs %u bytes, %u entries, mounted=%d\n",
                 static_cast<unsigned long>(arch::initramfs_size()),
                 static_cast<unsigned long>(fs::entry_count()),
                 fs::mounted() ? 1 : 0);
    if (!fs::mounted()) { return false; }
    if (fs::entry_count() == 0) { return false; }

    /* 逐个把条目名打出来 —— 这样"归档里到底有什么"是看得见的 */
    char nm[64]{};
    for (lib::usize i = 0; i < fs::entry_count(); ++i) {
        if (!fs::name_at(i, nm, sizeof(nm))) { return false; }
        if (i == 0) { lib::kprintf("[m0] fs: entries ="); }
        lib::kprintf(" %s", nm);
    }
    lib::kprintf("\n");

    /* 按路径打开并读一段（内核侧） */
    const auto e = fs::open("/hello.txt");
    if (!e.has_value()) { return false; }

    char buf[64]{};
    const auto r = fs::read_at(e.value(), 0, buf, sizeof(buf) - 1);
    if (!r.has_value() || r.value() == 0) { return false; }
    lib::kprintf("[m0] fs: /hello.txt (%u bytes) = \"%s\"\n",
                 static_cast<unsigned long>(r.value()), buf);

    /* 不存在的路径必须报错，而不是"打开成功" */
    if (fs::open("/nope").has_value()) { return false; }
    /* 越界的读位置必须返回 0（POSIX 语义），不是错误 */
    const auto past = fs::read_at(e.value(), 1u << 20, buf, 8);
    if (!past.has_value() || past.value() != 0) { return false; }
    return true;
}

//  ---- 用户态与进程 ----
// @see M0-11
// @see M0-13
// @see V8
// @see V10
//
// 一个共用的运行器，按依赖顺序做六件事：
//   1. 建地址空间（`vm::create_user_address_space`）
//   2. 把 ELF 装载进去（`vm::load_elf`）
//   3. 映射用户栈（`vm::map_user_stack`）
//   4. 映射信号蹦床页（`vm::map_signal_trampoline`）
//   5. 分配并清零 trap 栈，然后登记成进程（`proc::create_root`）
//   6. 起执行体（`sched::spawn`）并等它跑完（`sched::run_all`）
// 引导起的第一个进程与 `clone` 出的子进程走同一个执行体入口
// （`syscall::user_entry_fn`），它从 `tcb::user_data` 里读"我是谁"。

struct User_run {
    bool     ok        = false;   // F14
    lib::u64 exit_code = 0;
};

//  程序从 initramfs 里取 —— `/init`、`/bin/echo` 这些路径是真的路径了，
// 不再是内核里一张按名字硬编码的表。
[[nodiscard]] User_run run_user_image(const char* path, const char* name) noexcept
{
    User_run out{};

    const auto ent = fs::open(path);
    if (!ent.has_value()) {
        lib::kprintf("[m0] %s: open(%s) FAILED err=%u\n", name, path,
                     static_cast<unsigned long>(ent.error()));
        return out;
    }
    const auto img = fs::entry_span(ent.value());
    if (!img.has_value()) { return out; }

    auto as = vm::create_user_address_space();
    if (!as.has_value()) { return out; }

    const auto loaded = vm::load_elf(as.value(), img.value());
    if (!loaded.has_value()) {
        lib::kprintf("[m0] %s: ELF load FAILED err=%u\n", name,
                     static_cast<unsigned long>(loaded.error()));
        //   失败路径必须回收半装的地址空间（O2）：`exec_into` 早已修，
        // 引导路径原先直接 return，把根表/页表/已映射的叶帧全漏在帧池里。
        proc::free_user_pages(as.value());
        return out;
    }
    lib::kprintf("[m0] %s: %s -> ELF %u bytes, entry=0x%x end=0x%x\n", name, path,
                 static_cast<unsigned long>(img.value().size()),
                 static_cast<unsigned long>(loaded.value().entry),
                 static_cast<unsigned long>(loaded.value().end));

    const auto stop = vm::map_user_stack(as.value());
    if (!stop.has_value()) { proc::free_user_pages(as.value()); return out; }   //  O2

    //  信号返回蹦床页（信号蹦床）：引导起的第一个地址空间也要有，
    // 否则它一装信号处理器就会在返回时踩进未映射地址。
    const auto tramp = vm::map_signal_trampoline(as.value());
    if (!tramp.has_value()) { proc::free_user_pages(as.value()); return out; }

    //  trap 栈：`Trap_stack_pages` 页连续帧，帧放在栈顶之下 `sizeof(Trap_frame)` 字节
    // （`arch_enter_user` 据此设 `sscratch`）。1 页不够 —— 见 `proc.hpp`。
    const auto tstack = vm::alloc_frame_run(proc::Trap_stack_pages);
    //   清零 trap 栈：入口只在 FS != Off 时保存/恢复浮点区，FS=Off 时那 272 字节
    // 会是上一个使用者的残值（防御性清零，代价 2 页）。
    if (tstack.has_value()) {
        for (lib::usize i = 0; i < proc::Trap_stack_pages; ++i) {
            arch::zero_page_pa(tstack.value().raw + i * vm::PAGE_SIZE);
        }
    }
    if (!tstack.has_value()) { proc::free_user_pages(as.value()); return out; }   //  O2
    const u64 ttop     = proc::trap_stack_top(tstack.value());
    const u64 frame_va = ttop - sizeof(arch::Trap_frame);

    //  `sstatus_user` 显式带 FS = Dirty(3)。
    // @see ADR-0020
    // 不这么写就得依赖"boot.S 置的 FS 会沿 sstatus 传播到这里"这个隐式链条；
    // 而 U 态一旦 FS=Off，用户的第一条 FP 指令就是非法指令（busybox 是硬浮点）。
    const u64 sstatus_user = ((arch::read_sstatus() & ~(1ull << 8)) | (1ull << 5))
                             | (3ull << 13);                                         // SPP=0，SPIE=1，FS=Dirty
    arch::store_u64(frame_va + 16,  stop.value());
    arch::store_u64(frame_va + 256, loaded.value().entry);
    arch::store_u64(frame_va + 264, sstatus_user);
    //   入口寄存器要明确置 0，不能靠物理帧"碰巧是干净的"。
    // `a0 = 0`（不传参数）、`a1`/`a2` = 0、`x[0]` 恒 0。
    arch::store_u64(frame_va + 0,  0);
    arch::store_u64(frame_va + 80, 0);
    arch::store_u64(frame_va + 88, 0);
    arch::store_u64(frame_va + 96, 0);
    //  最容易漏的地方（也是浮点上下文那条 ADR 的第三处）：FP 区必须显式清零。
    // `vm::alloc_frame_run` 从不清零它拿到的帧（`src/vm/phys.cpp:35-47`），
    // 所以不清的话，引导起的第一个进程读到的是上一个使用者（可能是页表、可能是
    // 内核栈）留在那 272 字节里的残值。`boot_seq` 的既有纪律就是"入口寄存器明确置 0"，
    // FP 区同理 —— 而且 `exec_into`（POSIX：execve 重置 FP）也遵守同一条。
    for (lib::u64 off = 272; off < 544; off += 8) {
        arch::store_u64(frame_va + off, 0);
    }

    /* 登记成进程（能力空间以引导空间为种子） */
    const auto pid = proc::create_root(as.value(), loaded.value().entry, stop.value(),
                                       frame_va, tstack.value().raw, cap::boot_space());
    if (pid == proc::No_pid) { return out; }

    //  为第一个用户进程铸造根目录能力（7 个权利全给）。
    // 子进程走能力继承，拿到的是逐字镜像的槽位与代数，所以 `openat` 直接
    // 凭快照里的 `root_dir_cap` 检查权利，不需要另一张查找表。
    {
        auto& sp = proc::space_of(pid);
        const auto rc = sp.create<fs::Dir_obj, lib::GAll, fs::Dir_obj::full()>(0ull);
        if (rc.has_value()) {
            const auto snap = proc::get(pid);
            if (snap.has_value()) {
                auto ns = snap.value();
                ns.root_dir_cap = rc.value().id();
                proc::update(pid, ns);
            }
        }
    }

    const auto task = sched::spawn(&user_entry_fn, name);
    if (!task.has_value()) { return out; }
    proc::bind(task.value(), pid);

    out.ok = sched::run_all();

    vm::uninstall_user_space();
    const auto fin = proc::get(pid);
    out.exit_code = fin.has_value() ? fin.value().exit_code : 0;
    lib::kprintf("[m0] %s: pid=%u exit=%u\n", name,
                 static_cast<unsigned long>(pid), static_cast<unsigned long>(out.exit_code));
    proc::reap(pid);                       // 释放用户页、trap 栈
    return out;
}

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


//  ---- 通道 ----
// @see M0-10
// @see V7
// 判据是「L2：消息匹配」。
// 这里是继承与传递那道闸门第一次被代码检验：`Transfer` 只管跨主体传递。
[[nodiscard]] bool verify_channel() noexcept
{
    auto& sp = cap::boot_space();

    const auto ends = ipc::create(sp);
    if (!ends.has_value()) { return false; }
    const auto send_end = ends.value().send;
    const auto recv_end = ends.value().recv;

    /* 1.  纯数据消息往返 */
    ipc::Message m{};
    m.w0 = 0xAAAA'1111'2222'3333ull;
    m.w1 = 0xBBBB'4444'5555'6666ull;
    if (!ipc::send(sp, send_end, m).has_value()) { return false; }

    const auto got = ipc::recv(sp, recv_end);
    if (!got.has_value()) { return false; }
    if (got.value().w0 != m.w0 || got.value().w1 != m.w1) { return false; }
    lib::kprintf("[m0] chan: round trip ok (0x%x / 0x%x)\n", got.value().w0, got.value().w1);

    /* 2.  队列空时非阻塞地报 `Would_block`（不等待） */
    const auto empty = ipc::recv(sp, recv_end);
    if (empty.has_value() || empty.error() != ipc::Err::Would_block) { return false; }

    /* 3. 闸门：附一个没有 `Transfer` 的能力，必须被拒 */
    const auto no_xfer = sp.create<vm::Frame, lib::only(lib::Generic::Duplicate),
                                   vm::Frame::only(vm::Frame::R::Read)>(0x1234'5000ull);
    if (!no_xfer.has_value()) { return false; }

    ipc::Message with_cap{};
    with_cap.has_cap = true;
    with_cap.cap = no_xfer.value().id();

    const auto denied = ipc::send(sp, send_end, with_cap);
    if (denied.has_value()) { return false; }
    if (denied.error() != ipc::Err::No_transfer) { return false; }
    /* 被拒之后源能力必须还在 —— 不能"拒了但已经把槽位吃掉" */
    if (!sp.resolve(no_xfer.value()).has_value()) { return false; }

    /* 4.  带 `Transfer` 的可以送出去；移动语义：源槽位作废 */
    const auto xfer = sp.create<vm::Frame, lib::GAll,
                                vm::Frame::only(vm::Frame::R::Read)>(0x1234'6000ull);
    if (!xfer.has_value()) { return false; }

    ipc::Message ok_msg{};
    ok_msg.has_cap = true;
    ok_msg.cap = xfer.value().id();
    if (!ipc::send(sp, send_end, ok_msg).has_value()) { return false; }
    if (sp.resolve(xfer.value()).has_value()) { return false; }      // 源已作废

    const auto carried = ipc::recv(sp, recv_end);
    if (!carried.has_value() || !carried.value().has_cap) { return false; }
    const auto slot = sp.peek(carried.value().cap);
    if (!slot.has_value() || !slot.value().live) { return false; }
    if (slot.value().kind != cap::Kind::Frame) { return false; }
    if (slot.value().object != 0x1234'6000ull) { return false; }
    lib::kprintf("[m0] chan: cap moved through channel (obj=0x%x); "
                 "untransferable one REJECTED\n", slot.value().object);

    /* 5.  队列满时同样报 `Would_block`（非阻塞） */
    ipc::Message fill{};
    for (unsigned i = 0; i < ipc::Queue_len; ++i) {
        if (!ipc::send(sp, send_end, fill).has_value()) { return false; }
    }
    const auto full = ipc::send(sp, send_end, fill);
    if (full.has_value() || full.error() != ipc::Err::Would_block) { return false; }

    while (ipc::recv(sp, recv_end).has_value()) { }                  // 清空
    return true;
}

//  ---- 两个执行体交替输出 ----
// @see M0-9
// @see V6
//
// 分两阶段，因为出问题时必须能分清是哪一层：
// 1.  协作式 —— 执行体自己 `yield`；输出应当是确定的 ABABAB
// 2.  抢占式 —— 执行体不主动让，靠时钟中断切；输出顺序不确定，但两者必须都跑
// 第一次做真正的栈切换，所以先验1. 再验2. 。

//  忙等 `n` × 100 µs。参数单位写进名字与注释里 —— 初版在这里算错了一个数量级：
// `burn(5)` 只忙等 0.5 ms 而不是 50 ms，短于 10 ms 的时钟周期，因此抢占永远不发生，
// 而现象只是"ticks=0"（看起来像时钟坏了）。
void burn(lib::u64 hundred_us) noexcept
{
    const lib::u64 ticks_to_wait = hundred_us * 1000;   // 10 MHz 则 100 µs = 1000 tick
    const lib::u64 until = arch::read_time() + ticks_to_wait;
    while (arch::read_time() < until) { }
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
[[nodiscard]] bool verify_timer() noexcept
{
    if (!arch::register_timer_hook(&sched::on_tick)) { return false; }

    /* 钩子表是"单一命名的所有者"，重复注册必须被拒 —— 否则谁都能悄悄替换别人。 */
    if (arch::register_timer_hook(&sched::on_tick)) { return false; }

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

//  ---- 页表映射真的生效 ----
// @see M0-7
// @see V4
// 判据是「L2：高地址读写」—— 不是"PTE 写进去了"，是"那地址真能读写"。
[[nodiscard]] bool verify_vm_mapping() noexcept
{
    //  挑一个未被占用的上半天 VA：直映射在 VPN2 384–386、MMIO 在 256、蹦床恒等在 2。
    // 取 VPN2 = 400。
    //
    // ⚠️ 必须写成字面量，不能写 `DIRECT_BASE + 0x40'0000'0000ull` ——
    // 那个加法在 64 位下从低位溢出并回绕成 0x2000_0000_00（低半天！），
    // 而它恰好看上去像个合法地址，于是测试会"通过"，但用的不是你以为的 VA。
    // 这是本轮的实测教训：测试常量必须先自校验（见 docs/verify/README.md 的约定）。
    constexpr u64 kTestVa = 0xFFFF'FFE4'0000'0000ull;
    constexpr u64 kPat    = 0xDEAD'BEEF'CAFE'F00Dull;

    /* 测试常量的自校验 —— 三条都在编译期，错了就编译不过 */
    static_assert(kTestVa > vm::USER_LIMIT, "测试 VA 必须在上半天");
    static_assert(((kTestVa >> 30) & 0x1FFull) == 400ull, "VPN2 必须是 400（未被占用）");
    static_assert((kTestVa >> 38) == ((1ull << 26) - 1), "上半天必须是全 1 的规范形");

    auto cur = vm::current_address_space();
    if (vm::is_mapped(cur, kTestVa)) { return false; }        // 前置：该 VA 本来是空的

    const auto data = vm::alloc_frame();
    if (!data.has_value()) { return false; }

    /* 1.  建映射（U=0，可读写） */
    const auto m = vm::map(cur, kTestVa, data.value(), vm::Map_flags{ true, true, false, false });
    if (!m.has_value()) { return false; }

    const auto pte = vm::pte_at(cur, kTestVa);
    if (!pte.has_value() || !arch::pte_is_valid(pte.value()) ||
        !arch::pte_is_leaf(pte.value())) { return false; }
    if (arch::pte_pa(pte.value()) != data.value().raw) { return false; }
    if (arch::pte_is_user(pte.value())) { return false; }

    /* 2. 本项的判据：高地址真的能读写 */
    arch::store_u64(kTestVa, kPat);
    const u64 back = arch::load_u64(kTestVa);
    lib::kprintf("[m0] vm: va=0x%x -> pa=0x%x  wrote=0x%x read=0x%x -> %s\n",
                 kTestVa, data.value().raw, kPat, back, (back == kPat) ? "MATCH" : "MISMATCH");
    if (back != kPat) { return false; }

    /* 3.  解除映射 */
    if (!vm::unmap(cur, kTestVa).has_value()) { return false; }
    if (vm::is_mapped(cur, kTestVa)) { return false; }

    //  4.   R4 回归测试：用户页不得装在内核地址上
    // 用 PLIC 的内核映射地址（X12 报出的那个形态）试装一个 U=1 页，必须被拒。
    const auto bad = vm::map(cur, vm::mmio_kva(vm::PLIC_PA), data.value(),
                             vm::Map_flags{ true, false, false, true });
    if (bad.has_value()) { return false; }
    if (bad.error() != vm::Map_err::Out_of_window) { return false; }

    /* 5.  用户页装在用户窗口内合法；SUM 打开后 S 模式确实能读写它 */
    constexpr u64 kUserVa = 0x0000'0000'2000'0000ull;          // 512 MiB，在 v1 的 1 GiB 窗口内
    const auto um = vm::map(cur, kUserVa, data.value(), vm::Map_flags{ true, true, false, true });
    if (!um.has_value()) { return false; }

    const auto upte = vm::pte_at(cur, kUserVa);
    if (!upte.has_value() || !arch::pte_is_user(upte.value())) { return false; }
    /* U 与 G 不可同现（用户映射不得标全局） */
    if ((upte.value() & arch::PteGlobal) != 0) { return false; }

    arch::set_sum(true);
    arch::store_u64(kUserVa, kPat);
    const u64 uback = arch::load_u64(kUserVa);
    arch::set_sum(false);                                       // 立刻关掉
    lib::kprintf("[m0] vm: user va=0x%x (SUM on) read=0x%x -> %s\n",
                 kUserVa, uback, (uback == kPat) ? "MATCH" : "MISMATCH");
    if (uback != kPat) { return false; }
    if (!vm::unmap(cur, kUserVa).has_value()) { return false; }

    //  6.  新建一张独立的地址空间（不装入 satp）：练习根表分配与遍历，
    // 并验证两张表互不影响。
    auto fresh = vm::create_address_space();   // 非 const：后面要往里 map
    if (!fresh.has_value()) { return false; }
    if (vm::is_mapped(fresh.value(), kTestVa)) { return false; }
    const auto fm = vm::map(fresh.value(), kTestVa, data.value(),
                            vm::Map_flags{ true, false, false, false });
    if (!fm.has_value()) { return false; }
    if (!vm::is_mapped(fresh.value(), kTestVa)) { return false; }
    if (vm::is_mapped(cur, kTestVa)) { return false; }        // 互不影响

    vm::free_frame(data.value());
    lib::kprintf("[m0] vm: high-va map/rw/unmap OK; independent AS OK; "
                 "user page outside window REJECTED\n");
    return true;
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

//  ---- 能力表 ----
// @see M0-6
// @see V3
// 这是能力模型、`Cap` 形态、继承闸门三份决定
// @see ADR-0006
// @see ADR-0010
// @see ADR-0012
// 第一次被代码检验。
[[nodiscard]] bool verify_cap() noexcept
{
    auto& sp = cap::boot_space();

    const auto frame = vm::alloc_frame();
    if (!frame.has_value()) { return false; }

    //  铸造：权利取引导默认值 {Read, Map}（定义见 ADR-0016 §1.2，参见之）。
    // @see ADR-0016
    const auto c = sp.create<vm::Frame, lib::GAll, vm::Frame::boot_default()>(frame.value().raw);
    if (!c.has_value()) { return false; }
    if (!sp.resolve(c.value()).has_value()) { return false; }
    if (sp.resolve(c.value()).value() != frame.value().raw) { return false; }

    /* 派生：衰减到 {Read}（编译期 S2 ⊆ S + 运行期 S2 ⊆ slot.rights） */
    const auto ro = sp.derive<vm::Frame, lib::GAll, vm::Frame::boot_default(), lib::GAll,
                              vm::Frame::only(vm::Frame::R::Read)>(c.value());
    if (!ro.has_value()) { return false; }
    if (ro.value().id() == c.value().id()) { return false; }     // 派生占新槽位

    //  空能力必须无效。
    //
    // 注意不能用 `Frame::CapFactory::make(...)` 来造它 —— 那需要 `Mint_token`，
    // 而初版这么写时编译器直接拒绝了我（"calling a private constructor"）。
    // 那条拒绝正是"能力不可伪造"的实测证据。空能力只需默认构造。
    if (sp.resolve(lib::Cap<vm::Frame>{}).has_value()) { return false; }
    if (sp.resolve(ro.value()).value() != frame.value().raw) { return false; }

    /* 释放的效果：条目代数递增，于是旧的 `Cap` 立即失效（重放拿不到东西） */
    const auto before = sp.live_count();
    if (!sp.release(c.value().id())) { return false; }
    if (!sp.release(ro.value().id())) { return false; }
    if (sp.live_count() + 2 != before) { return false; }
    if (sp.resolve(c.value()).has_value()) { return false; }

    vm::free_frame(frame.value());
    lib::kprintf("[m0] cap: create/derive/release OK, live=%u (was %u)\n",
                 static_cast<unsigned long>(sp.live_count()),
                 static_cast<unsigned long>(before));
    return true;
}

//  ---- 物理帧分配与回收 ----
// @see M0-5
// @see V2
//
// 刻意不在内核里把池取空：L1 已用全新池测过耗尽路径，而内核取空后
// 后续里程碑就没有帧可用了。所以这里只验证"分配—归还—计数自洽"。
// 归还时不必记住地址：上面已验证分配是连续首次适配，故地址可推算。
[[nodiscard]] bool verify_phys() noexcept
{
    const Phys_addr reserved_end{ arch::kernel_end_pa() };
    vm::init(reserved_end);

    const usize total    = vm::frames_total();
    const usize reserved = vm::frames_reserved();
    const usize free0    = vm::frames_free();
    lib::kprintf("[m0] frames total=%u reserved=%u free=%u (kernel_end=0x%x)\n",
                 static_cast<unsigned long>(total), static_cast<unsigned long>(reserved),
                 static_cast<unsigned long>(free0),
                 static_cast<unsigned long>(reserved_end.raw));

    /* 帧数由 RAM_SIZE 推导，不写死 —— 内存大小是构建系统给的 */
    if (total != vm::Frame_count)             { return false; }
    if (reserved != reserved_frames_up_to(reserved_end)) { return false; }
    if (free0 != total - reserved)            { return false; }

    /* 第一次分配必须落在保留区之后 */
    const auto first = vm::alloc_frame();
    if (!first.has_value())                   { return false; }
    if (first.value().raw < reserved_end.raw) { return false; }
    if (!vm::in_ram(first.value()) || !vm::is_page_aligned(first.value())) { return false; }

    /* 连续 256 帧：必须逐个递增 —— 这样归还时才能按算术推算地址 */
    constexpr usize kN = 256;
    Phys_addr prev = first.value();
    for (usize i = 1; i < kN; ++i) {
        const auto f = vm::alloc_frame();
        if (!f.has_value() || f.value().raw != prev.raw + vm::PAGE_SIZE) { return false; }
        prev = f.value();
    }
    if (vm::frames_free() != free0 - kN)      { return false; }

    for (usize i = 0; i < kN; ++i) {
        vm::free_frame(Phys_addr{ first.value().raw + i * vm::PAGE_SIZE });
    }
    lib::kprintf("[m0] alloc/free %u frames -> free=%u (expect %u)\n",
                 static_cast<unsigned long>(kN),
                 static_cast<unsigned long>(vm::frames_free()),
                 static_cast<unsigned long>(free0));
    return vm::frames_free() == free0;
}

} // namespace

extern "C" void kernel_main() noexcept
{
    install_effects();

    //  尽早换成真正的 trap 向量（引导早期用的是 `boot.S` 里那个无栈版本，
    // 它只能报错停机）。必须在打开任何中断之前。
    arch::install_trap_vector();

    //  系统调用的入口：`arch` 定义钩子，本模块（组合根）注册。
    // @see ADR-0017
    if (!arch::register_ecall_hook(&syscall::on_user_ecall)) { lib::panic("ecall hook busy"); }
    /* U 态无法处理的异常就杀掉该进程，不 panic 内核。见 `syscall::on_user_fault`。 */
    if (!arch::register_fault_hook(&syscall::on_user_fault)) { lib::panic("fault hook busy"); }
    if (!sched::register_switch_hook(&syscall::switch_to_process)) { lib::panic("switch hook busy"); }

    lib::puts("\n[m0] v1 kernel: boot ok\n");

    print_hex("sbi spec", static_cast<u64>(arch::sbi_call(0x10, 0).value));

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

    if (!verify_cap())               { lib::panic("capability table produced a wrong result (V3)"); }
    lib::puts("[m0] cap table OK\n");

    if (!verify_sstc())              { lib::panic("stimecmp not writable from S-mode (Sstc)"); }
    lib::puts("[m0] sstc OK\n");

    if (!verify_direct_map_full())   { lib::panic("direct map does not cover all of RAM"); }
    lib::puts("[m0] direct map OK\n");

    if (!verify_vm_mapping())        { lib::panic("page table mapping not effective (V4)"); }
    lib::puts("[m0] vm map OK\n");

    if (!verify_timer())             { lib::panic("timer interrupt did not tick (V5)"); }
    lib::puts("[m0] timer OK\n");

    if (!verify_sched())             { lib::panic("two execution entities did not alternate (V6)"); }
    lib::puts("[m0] sched OK\n");

    if (!verify_channel())           { lib::panic("channel message round trip failed (V7)"); }
    //   自检用过的通道全部回收：`g_queues` 是全局的，不回收就会占着槽位、
    // 而且通道自检的最后一项故意把队列填满，于是后续程序会拿到一个满队列的通道。
    ipc::release_all();
    lib::puts("[m0] chan OK\n");

    if (!verify_blk())               { lib::panic("virtio-blk not usable (V12)"); }
    lib::puts("[m0] blk OK\n");

    if (!verify_fs())                { lib::panic("read-only initramfs is broken (V11)"); }
    lib::puts("[m0] fs OK\n");

    if (!verify_user_mode())         { lib::panic("user-mode program did not run (V8)"); }
    lib::puts("[m0] user OK\n");

    if (!verify_processes())         { lib::panic("fork+exec test failed (V10)"); }
    lib::puts("[m0] proc OK\n");

    lib::puts("[m0] V0 reached. halting.\n");
    arch::halt();
}

} // namespace kernel::syscall
