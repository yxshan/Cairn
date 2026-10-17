#include <kernel/arch/mem.hpp>
#include <kernel/arch/timer.hpp>
#include <kernel/dev/core_trace.hpp>
#include <kernel/dev/trace.hpp>
#include <kernel/vm/addr.hpp>

/**
 * @brief 结构化事件通道的副作用层：静态环形缓冲的写入口 + virtio-serial 的 emerg_wr 出口。
 *
 * @resp    维护环形缓冲与事件序号；把每条事件用小端分帧镜像到 `emerg_wr`；
 *          在崩溃路径上先落地 `panic_rec` 再送一行 emerg 文本。
 * @nonresp 不做格式化、不分配、不建队列、不写设备 status、不处理中断；
 *          环形缓冲之外没有任何状态要恢复。
 * @onfail  设备不在场时镜像静默丢弃（环形缓冲照写）；本模块没有失败返回。
 *
 * @note 为什么只碰两个寄存器：MagicValue / Version / DeviceID 用来认出设备，
 *       `emerg_wr` 用来送字节。不写 status 是规范允许的（"即使未配置也必须允许写"），
 *       不建队列是因为崩溃时队列不可信 —— 规范自己把 `emerg_wr` 的存在理由写成
 *       "灾难性故障（例如 virtio ring 损坏）"。
 * @warning `dsh_trace_ring` / `dsh_trace_seq` / `dsh_trace_panic` 是宿主工具的接口
 *          （C 链接，符号名不带修饰）。改名等于改协议，宿主会找不到它们。
 * @see S4.7
 * @see docs/v1/检查系统-L3L2.md
 */

namespace kernel::dev {

namespace {

using lib::u32;
using lib::u64;

/* virtio-mmio 寄存器（modern，version 2）。这里只用得上四个。 */
constexpr u64 R_magic     = 0x000;
constexpr u64 R_version   = 0x004;
constexpr u64 R_device_id = 0x008;
constexpr u64 R_emerg_wr  = 0x108;   // 单次 32 位写送一个字节，不需要队列

constexpr u32 Magic_value     = 0x7472'6976u;   // "virt"
constexpr u32 Dev_id_console  = 3;              // virtio-console

constexpr u64 Slot_pa0    = 0x1000'1000ull;     // DT 实测的第一个 virtio-mmio 槽位
constexpr u64 Slot_count  = 8;
constexpr u64 Slot_stride = 0x1000;

//  单一命名的所有者：emerg_wr 的基址。0 表示没有 virtio-serial，镜像静默丢弃。
constinit u64 g_emerg_base = 0;

//  emerg_wr 的一个字节：不查设备是否配置过，也不看 status —— 规范允许这么用。
void emerg_word(u32 w) noexcept
{
    if (g_emerg_base == 0) { return; }
    arch::mmio_write32(g_emerg_base + R_emerg_wr, w);
}

//  emerg_wr 一次只送一个字符（低 8 位），所以多字节量要逐字节写。
//
//  为什么每个字节都或上 0x100：QEMU 的实现（hw/char/virtio-serial-bus.c 的
//  set_config，v11.0.0）把"写入值恰好为 0"直接当作"没有紧急写"而返回，一个字节
//  都不发。规范只 SHOULD 把低 8 位送出去，所以这条流本来就是尽力而为：
//  或上 0x100 之后，任何"按低 8 位解释"的设备都能收到正确的字节，
//  QEMU 也不会再把 0 当成空操作。权威通路始终是环形缓冲的宿主 dump。
void emerg_byte(u32 b) noexcept { emerg_word(0x100u | (b & 0xFFu)); }

//  崩溃路径的十六进制：不能借 lib 的 kprintf（那条会走控制台，顺序就反了）。
void emerg_hex(u64 v) noexcept
{
    bool started = false;
    for (int shift = 60; shift >= 0; shift -= 4) {
        const auto digit = static_cast<u32>((v >> shift) & 0xFu);
        if (!started && digit == 0 && shift != 0) { continue; }
        started = true;
        const auto ch = static_cast<u32>(digit < 10 ? ('0' + digit) : ('a' + (digit - 10)));
        emerg_word(ch);
    }
}

void emerg_text(const char* s) noexcept
{
    for (; *s != '\0'; ++s) { emerg_word(static_cast<u32>(static_cast<unsigned char>(*s))); }
}

} // namespace

//  宿主 dump 的三个锚点。C 链接：符号名不带修饰，宿主工具在 ELF 符号表里按名字查。
//  放在这里而不是 `namespace { }` 里是刻意的：它们是本模块对宿主的公开接口。
extern "C" {
constinit Trace_rec  dsh_trace_ring[Trace_ring_recs]{};
constinit lib::u64   dsh_trace_seq = 0;
constinit Panic_rec  dsh_trace_panic{};
}

namespace trace {

bool init() noexcept
{
    for (u64 i = 0; i < Slot_count; ++i) {
        const u64 base = vm::mmio_kva(Slot_pa0 + i * Slot_stride);
        if (arch::mmio_read32(base + R_magic) != Magic_value) { continue; }
        //  只认 modern（version 2）：emerg_wr 的偏移是 1.0 规范的布局。
        if (arch::mmio_read32(base + R_version) != 2) { continue; }
        if (arch::mmio_read32(base + R_device_id) != Dev_id_console) { continue; }
        g_emerg_base = base;
        return true;
    }
    return false;
}

void event(Trace_id id, u32 a, u32 b) noexcept
{
    const auto ts = static_cast<u32>(arch::read_time());
    const auto s = dsh_trace_seq;

    //  先写记录、再递增序号：宿主读到 seq 时，它之前的那条记录已经写完了。
    dsh_trace_ring[trace_slot(s)] = make_trace_rec(id, a, b, ts);
    dsh_trace_seq = s + 1;

    //  正常路径的出口（阶段 1 只用 emerg_wr）：把记录按小端写成 20 字节的一帧
    //  （4 字节分帧魔数 + 16 字节记录）。emerg_wr 一次只送一个字符，所以每字节一次写。
    const u32 frame[5] = { Trace_frame_magic, static_cast<u32>(id), a, b, ts };
    for (u32 w : frame) {
        emerg_byte(w);
        emerg_byte(w >> 8);
        emerg_byte(w >> 16);
        emerg_byte(w >> 24);
    }
}

u64 seq() noexcept { return dsh_trace_seq; }

bool emerg_ready() noexcept { return g_emerg_base != 0; }

void panic(Panic_rec const& r) noexcept
{
    //  先落地：宿主 dump 是"内核已经不能配合"时的唯一证据，不能依赖控制台还活着。
    dsh_trace_panic = r;

    //  环形缓冲里也留一条，宿主的解码器因此能在事件流末尾看到崩溃点。
    event(Trace_id::Panic, static_cast<u32>(r.scause), static_cast<u32>(r.trace_seq));

    //  再送那一行：崩溃路径的第一条输出必须走 emerg_wr（不碰队列），
    //  控制台输出由 lib::panic 在本函数返回之后进行。
    emerg_text("PANIC scause=0x");
    emerg_hex(r.scause);
    emerg_text(" sepc=0x");
    emerg_hex(r.sepc);
    emerg_text(" seq=0x");
    emerg_hex(r.trace_seq);
    emerg_text("\n");
}

} // namespace trace

} // namespace kernel::dev
