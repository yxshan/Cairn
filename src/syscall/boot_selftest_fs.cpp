/**
 * @brief 引导自检：块设备与只读 initramfs。
 *
 * 从 `boot_seq.cpp` 拆出的一组自检，判据与验收记录里对应阶段的条款对应。
 *
 * @resp    提供 2 项自检（块设备、文件系统）。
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

// 引导完成一次真实的设备刷新，保留支持仅扇区读写的设备的启动路径。
[[nodiscard]] static bool verify_blk_flush(u64 count) noexcept
{
    const auto result = dev::flush();
    if (result.has_value()) {
        lib::kprintf("[m0] blk: flush OK; 下次开机应当是第 %u 次\n",
                     static_cast<unsigned long>(count));
        return true;
    }
    if (result.error() == dev::Blk_err::Unsupported) {
        lib::kprintf("[m0] blk: flush unsupported; 已完成扇区写入\n");
        return true;
    }
    lib::kprintf("[m0] blk: flush failed err=%u\n",
                 static_cast<unsigned long>(result.error()));
    return false;
}

//  ---- 块设备与持久化 ----
// @see M0-15
// @see V12
// 判据：`virtio-blk + 持久化`，L3 是"重启后数据仍在"。
//
// 内核侧装载超块、打印启动计数、加一写回并检查刷新。
// 跨重启的判据由 Makefile 的两趟 QEMU 运行完成（同一块磁盘镜像）——
// 单次运行证明不了持久化。
static bool empty_test_header() noexcept
{
    lib::u8 bytes[dev::Sector_size]{};
    if (!dev::read_sector(dev::Super_lba, bytes).has_value()) { return false; }
    for (const auto byte : bytes) {
        if (byte != 0) { return false; }
    }
    return true;
}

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

    if (dev::capacity_sectors() != 2048) { return false; }
    dev::Superblock sb{};
    const auto loaded = dev::load_super();
    if (loaded.has_value()) {
        sb = loaded.value();
        lib::kprintf("[m0] blk: 超块有效，**这是第 %u 次开机**\n",
                     static_cast<unsigned long>(sb.boot_count));
    } else {
        if (!empty_test_header()) { return false; }
        sb.magic = dev::Super_magic;
        sb.version = dev::Super_version;
        sb.boot_count = 0;
        lib::kprintf("[m0] blk: 超块无效 —— 当作全新磁盘\n");
    }

    sb.boot_count += 1;
    sb.checksum = dev::super_checksum(sb);
    if (!dev::store_super(sb).has_value()) { return false; }
    return verify_blk_flush(sb.boot_count);
}
//  ---- 只读 initramfs ----
// @see M0-14
// @see V11
// 判据：`VFS + 只读 initramfs`，L3 是 open/read/close。
// 内核侧的检查在这里；端到端的那一半在用户程序 `init` 里（它真的 open/read/close）。
[[nodiscard]] bool verify_fs() noexcept
{
    fs::mount(lib::Span<const lib::u8>{ arch::initramfs_begin(), arch::initramfs_size() });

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

} // namespace kernel::syscall
