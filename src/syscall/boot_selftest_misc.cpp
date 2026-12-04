/**
 * @brief 引导自检：库、能力表与通道。
 *
 * 从 `boot_seq.cpp` 拆出的一组自检，判据与验收记录里对应阶段的条款对应。
 *
 * @resp    提供 3 项自检（库、能力表、通道）。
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
//  ---- 能力表 ----
// @see M0-6
// @see V3
// 这是能力模型、`Cap` 形态、继承闸门三份决定
// @see ADR-0006
// @see ADR-0010
// @see ADR-0012
// 第一次被代码检验。
/* ELF 类型必须被检查：v1 只认静态 ET_EXEC。这里用合成头验证
 * 「ET_EXEC 解析成功、ET_DYN 与 ET_REL 被拒」。
 * （参见 docs/v1/代码审计-待修复问题-2026-12-04.md 第 9 条） */
[[nodiscard]] bool verify_elf_type() noexcept
{
    lib::u8 img[64 + 56]{};
    img[0] = 0x7F; img[1] = 'E'; img[2] = 'L'; img[3] = 'F';
    img[4] = 2;                          // ELFCLASS64
    img[5] = 1;                          // ELFDATA2LSB
    img[0x10] = 2; img[0x11] = 0;        // e_type = ET_EXEC
    img[0x12] = 243; img[0x13] = 0;      // e_machine = EM_RISCV
    img[0x18] = 0; img[0x19] = 0; img[0x1A] = 1;   // e_entry = 0x10000
    img[0x20] = 64;                      // e_phoff = 64
    img[0x36] = 56;                      // e_phentsize
    img[0x38] = 1;                       // e_phnum

    if (!vm::parse_elf_header({ img, sizeof(img) }).has_value()) { return false; }
    img[0x10] = 3;                       // e_type = ET_DYN
    if (vm::parse_elf_header({ img, sizeof(img) }).has_value()) { return false; }
    img[0x10] = 1;                       // e_type = ET_REL
    return !vm::parse_elf_header({ img, sizeof(img) }).has_value();
}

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
//  ---- 通道 ----
// @see M0-10
// @see V7
// 判据是「L2：消息匹配」。
// 这里是继承与传递那道闸门第一次被代码检验：`Transfer` 只管跨主体传递。
/* 闸门与移动语义：附一个没有 `Transfer` 的能力必须被拒（且源能力还在），
 * 带 `Transfer` 的可以送出且源槽位作废。 */
[[nodiscard]] bool verify_channel_gate(cap::Space& sp, auto const& send_end,
                                       auto const& recv_end) noexcept
{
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
    return true;
}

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

} // namespace kernel::syscall
