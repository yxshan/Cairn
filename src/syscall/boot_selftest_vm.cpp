/**
 * @brief 引导自检：地址空间与物理帧（页表、直接映射、映射、帧账目）。
 *
 * 从 `boot_seq.cpp` 拆出的一组自检，判据与验收记录里对应阶段的条款一一对应。
 * 这一组只读内核自己的页表与帧池，不碰文件系统与进程。
 *
 * @resp    提供 7 项自检（高半区、页表与汇编一致、地址空间核心、直接映射完整、映射、物理帧账目）。
 * @nonresp 不做任何状态的修正，也不负责启动编排（那在 `boot_seq.cpp` 的 `kernel_main`）。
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
//  ---- 页表映射真的生效 ----
// @see M0-7
// @see V4
// 判据是「L2：高地址读写」—— 不是"PTE 写进去了"，是"那地址真能读写"。
/* 第 4、5 段：用户页不得装在内核地址上；装在用户窗口内合法，且 SUM 打开后
 * S 模式确实能读写它（写读之后立刻关掉 SUM）。 */
[[nodiscard]] bool verify_vm_user_window(vm::Address_space& cur, Phys_addr data, u64 kPat) noexcept
{
    //  4.   R4 回归测试：用户页不得装在内核地址上
    // 用 PLIC 的内核映射地址（X12 报出的那个形态）试装一个 U=1 页，必须被拒。
    const auto bad = vm::map(cur, vm::mmio_kva(vm::PLIC_PA), data,
                             vm::Map_flags{ true, false, false, true });
    if (bad.has_value()) { return false; }
    if (bad.error() != vm::Map_err::Out_of_window) { return false; }

    /* 5.  用户页装在用户窗口内合法；SUM 打开后 S 模式确实能读写它 */
    constexpr u64 kUserVa = 0x0000'0000'2000'0000ull;          // 512 MiB，在 v1 的 1 GiB 窗口内
    const auto um = vm::map(cur, kUserVa, data, vm::Map_flags{ true, true, false, true });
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
    return true;
}

/* 第 6 段：新建一张独立地址空间（不装入 satp），练习根表分配与遍历，
 * 并验证它与当前地址空间互不影响。 */
[[nodiscard]] bool verify_vm_independent_as(vm::Address_space& cur, Phys_addr data, u64 test_va) noexcept
{
    //  6.  新建一张独立的地址空间（不装入 satp）：练习根表分配与遍历，
    // 并验证两张表互不影响。
    auto fresh = vm::create_address_space();   // 非 const：后面要往里 map
    if (!fresh.has_value()) { return false; }
    if (vm::is_mapped(fresh.value(), test_va)) { return false; }
    const auto fm = vm::map(fresh.value(), test_va, data,
                            vm::Map_flags{ true, false, false, false });
    if (!fm.has_value()) { return false; }
    if (!vm::is_mapped(fresh.value(), test_va)) { return false; }
    if (vm::is_mapped(cur, test_va)) { return false; }        // 互不影响
    return true;
}

/* 建映射、核对 PTE、读写一次、解除映射。
 *
 * 抽出来的原因：这四步有 4 条连续的失败返回，留在 `verify_vm_mapping` 里会把
 * "窗口外必须拒""独立地址空间"两项挤到 40 行之外；而那两项才是这个自检的重点。
 * 顺序不变：映射必须先建好才能核对 PTE，PTE 核对过之后才能读写。 */
[[nodiscard]] bool verify_vm_map_rw(vm::Address_space& cur, u64 va, u64 pat,
                                    Phys_addr data) noexcept
{
    /* 1.  建映射（U=0，可读写） */
    const auto m = vm::map(cur, va, data, vm::Map_flags{ true, true, false, false });
    if (!m.has_value()) { return false; }

    const auto pte = vm::pte_at(cur, va);
    if (!pte.has_value() || !arch::pte_is_valid(pte.value()) ||
        !arch::pte_is_leaf(pte.value())) { return false; }
    if (arch::pte_pa(pte.value()) != data.raw) { return false; }
    if (arch::pte_is_user(pte.value())) { return false; }

    /* 2. 本项的判据：高地址真的能读写 */
    arch::store_u64(va, pat);
    const u64 back = arch::load_u64(va);
    lib::kprintf("[m0] vm: va=0x%x -> pa=0x%x  wrote=0x%x read=0x%x -> %s\n",
                 va, data.raw, pat, back, (back == pat) ? "MATCH" : "MISMATCH");
    if (back != pat) { return false; }

    /* 3.  解除映射 */
    if (!vm::unmap(cur, va).has_value()) { return false; }
    return !vm::is_mapped(cur, va);
}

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

    if (!verify_vm_map_rw(cur, kTestVa, kPat, data.value())) { return false; }
    if (!verify_vm_user_window(cur, data.value(), kPat)) { return false; }
    if (!verify_vm_independent_as(cur, data.value(), kTestVa)) { return false; }

    vm::free_frame(data.value());
    lib::kprintf("[m0] vm: high-va map/rw/unmap OK; independent AS OK; "
                 "user page outside window REJECTED\n");
    return true;
}
//  ---- 物理帧分配与回收 ----
// @see M0-5
// @see V2
//
// 刻意不在内核里把池取空：L1 已用全新池测过耗尽路径，而内核取空后
// 后续里程碑就没有帧可用了。所以这里只验证"分配—归还—计数自洽"。
// 归还时不必记住地址：上面已验证分配是连续首次适配，故地址可推算。
/* 连续 256 帧：必须逐个递增 —— 这样归还时才能按算术推算地址。
 * 分配、核对、全部归还，最后要求帧数回到起点。 */
[[nodiscard]] bool verify_phys_sequential(Phys_addr first, usize free0) noexcept
{
    constexpr usize kN = 256;
    Phys_addr prev = first;
    for (usize i = 1; i < kN; ++i) {
        const auto f = vm::alloc_frame();
        if (!f.has_value() || f.value().raw != prev.raw + vm::PAGE_SIZE) { return false; }
        prev = f.value();
    }
    if (vm::frames_free() != free0 - kN)      { return false; }

    for (usize i = 0; i < kN; ++i) {
        vm::free_frame(Phys_addr{ first.raw + i * vm::PAGE_SIZE });
    }
    lib::kprintf("[m0] alloc/free %u frames -> free=%u (expect %u)\n",
                 static_cast<unsigned long>(kN),
                 static_cast<unsigned long>(vm::frames_free()),
                 static_cast<unsigned long>(free0));
    return vm::frames_free() == free0;
}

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

    return verify_phys_sequential(first.value(), free0);
}


} // namespace kernel::syscall
