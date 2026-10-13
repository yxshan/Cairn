#include <kernel/arch/mem.hpp>
#include <kernel/lib/console.hpp>
#include <kernel/dev/blk.hpp>
#include <kernel/vm/addr.hpp>
#include <kernel/vm/phys.hpp>

/* dev：virtio-blk over **virtio-mmio** 的驱动（V12）。
 *
 * 传输方式见 `04-dev` 的 D13（QEMU 源码为据）：不走 PCIe。
 * 完成靠**有界轮询** used ring（D8），v1 不用中断 —— 所以本文件里
 * **没有任何 PLIC 代码**，也不假装有。*/

namespace kernel::dev {

namespace {

using lib::u16;
using lib::u32;
using lib::u64;
using lib::usize;

/* ---- virtio-mmio 寄存器（modern，version 2）---- */
constexpr u64 R_magic       = 0x000;
constexpr u64 R_version     = 0x004;
constexpr u64 R_device_id   = 0x008;
constexpr u64 R_dev_feat    = 0x010;
constexpr u64 R_dev_feat_sel= 0x014;
constexpr u64 R_drv_feat    = 0x020;
constexpr u64 R_drv_feat_sel= 0x024;
constexpr u64 R_queue_sel   = 0x030;
constexpr u64 R_queue_num_max = 0x034;
constexpr u64 R_queue_num   = 0x038;
constexpr u64 R_queue_ready = 0x044;
constexpr u64 R_queue_notify= 0x050;
constexpr u64 R_status      = 0x070;
constexpr u64 R_qdesc_lo    = 0x080;
constexpr u64 R_qdesc_hi    = 0x084;
constexpr u64 R_qavail_lo   = 0x090;
constexpr u64 R_qavail_hi   = 0x094;
constexpr u64 R_qused_lo    = 0x0a0;
constexpr u64 R_qused_hi    = 0x0a4;
constexpr u64 R_config      = 0x100;

constexpr u32 Magic_value   = 0x7472'6976u;   // "virt"
constexpr u32 Dev_id_block  = 2;
constexpr u32 St_ack        = 1;
constexpr u32 St_driver     = 2;
constexpr u32 St_features_ok= 8;
constexpr u32 St_driver_ok  = 4;

/* 描述符标志：NEXT=1、WRITE=2（**设备可写**） */
constexpr u16 F_next  = 1;
constexpr u16 F_write = 2;

/* DMA 帧内部的其它偏移（三段区域在 `blk.hpp` 的纯核心里） */
constexpr u64 Req_hdr_off = 0x100;   // 16 字节请求头
constexpr u64 Data_off    = 0x200;   // 512 字节数据
constexpr u64 Status_off  = 0x400;   // 1 字节状态

constexpr u64 Slot_pa0    = 0x1000'1000ull;   // DT 实测的第一个 virtio-mmio 槽位
constexpr u64 Slot_count  = 8;
constexpr u64 Slot_stride = 0x1000;

/* F4 的单一命名的所有者 */
constinit u64  g_base  = 0;         // MMIO 基址（内核 VA）
constinit u64  g_cap   = 0;         // 容量（512 字节扇区）
constinit u64  g_dma_pa= 0;
constinit u64  g_dma_va= 0;
constinit u32  g_avail = 0;         // 已提交的 avail 下标
constinit u32  g_seen  = 0;         // 已观察到的 used 下标
constinit u64  g_probes= 0;
constinit bool g_ready = false;

/* 小端的逐字节读写（不 cast 结构体指针） */
inline u32 rd_le32(const lib::u8* p) noexcept
{
    return static_cast<u32>(p[0]) | (static_cast<u32>(p[1]) << 8) |
           (static_cast<u32>(p[2]) << 16) | (static_cast<u32>(p[3]) << 24);
}
inline u64 rd_le64(const lib::u8* p) noexcept
{
    return static_cast<u64>(rd_le32(p)) | (static_cast<u64>(rd_le32(p + 4)) << 32);
}
inline void wr_le32(lib::u8* p, u32 v) noexcept
{
    p[0] = static_cast<lib::u8>(v);         p[1] = static_cast<lib::u8>(v >> 8);
    p[2] = static_cast<lib::u8>(v >> 16);   p[3] = static_cast<lib::u8>(v >> 24);
}
inline void wr_le64(lib::u8* p, u64 v) noexcept
{
    wr_le32(p, static_cast<u32>(v));
    wr_le32(p + 4, static_cast<u32>(v >> 32));
}

inline void wr(u64 off, u32 v) noexcept { arch::mmio_write32(g_base + off, v); }
inline u32  rd(u64 off) noexcept { return arch::mmio_read32(g_base + off); }

inline void st8 (u64 o, lib::u8  v) noexcept { arch::store_u8 (g_dma_va + o, v); }
inline void st16(u64 o, u16 v) noexcept { arch::store_u16(g_dma_va + o, v); }
inline void st32(u64 o, u32 v) noexcept { arch::store_u32(g_dma_va + o, v); }
inline void st64(u64 o, u64 v) noexcept { arch::store_u64(g_dma_va + o, v); }
inline u16  ld16(u64 o) noexcept { return arch::load_u16(g_dma_va + o); }

/* 一次同步的读或写（轮询完成）。 */
[[nodiscard]] lib::Result<lib::Unit, Blk_err>
do_io(bool is_write, u64 lba, const lib::u8* wsrc, lib::u8* rdst) noexcept
{
    if (!g_ready) { return lib::Result<lib::Unit, Blk_err>{ lib::unexpected(Blk_err::Not_ready) }; }
    if (lba >= g_cap) {
        return lib::Result<lib::Unit, Blk_err>{ lib::unexpected(Blk_err::Out_of_range) };
    }

    /* ① 请求头 */
    const auto req = make_req(is_write, lba);
    st32(Req_hdr_off + 0, req.type);
    st32(Req_hdr_off + 4, req.reserved);
    st64(Req_hdr_off + 8, req.sector);
    st8(Status_off, 0xFF);                       // 设备不写就留下 0xFF ⇒ 会被当成错误

    /* ② 数据（写方向才需要拷进去） */
    if (is_write) {
        for (usize i = 0; i < Sector_size; ++i) { st8(Data_off + i, wsrc[i]); }
    }

    /* ③ 三个描述符 */
    st64(Desc_off + 0 * 16 + 0, g_dma_pa + Req_hdr_off);
    st32(Desc_off + 0 * 16 + 8, 16);
    st16(Desc_off + 0 * 16 + 12, F_next);
    st16(Desc_off + 0 * 16 + 14, 1);

    st64(Desc_off + 1 * 16 + 0, g_dma_pa + Data_off);
    st32(Desc_off + 1 * 16 + 8, static_cast<u32>(Sector_size));
    /* 读方向：数据缓冲由**设备写** ⇒ 要 WRITE 位；写方向不要 */
    st16(Desc_off + 1 * 16 + 12, static_cast<u16>(is_write ? F_next : (F_next | F_write)));
    st16(Desc_off + 1 * 16 + 14, 2);

    st64(Desc_off + 2 * 16 + 0, g_dma_pa + Status_off);
    st32(Desc_off + 2 * 16 + 8, 1);
    st16(Desc_off + 2 * 16 + 12, F_write);
    st16(Desc_off + 2 * 16 + 14, 0);

    /* ④ avail ring：先写环项，屏障，再发布 idx */
    st16(avail_ring_off(g_avail), 0);            // 链头 = 描述符 0
    arch::fence_rw();
    ++g_avail;
    st16(Avail_off + 2, static_cast<u16>(g_avail));
    arch::fence_rw();

    /* ⑤ 通知设备 */
    wr(R_queue_notify, 0);

    /* ⑥ 有界轮询 used ring */
    bool done = false;
    for (u64 spin = 0; spin < 50'000'000ull; ++spin) {
        arch::fence_rw();
        if (ld16(Used_off_aligned + 2) != static_cast<u16>(g_seen)) { done = true; break; }
    }
    if (!done) { return lib::Result<lib::Unit, Blk_err>{ lib::unexpected(Blk_err::Timeout) }; }
    g_seen = ld16(Used_off_aligned + 2);

    if (arch::load_u8(g_dma_va + Status_off) != 0) {
        return lib::Result<lib::Unit, Blk_err>{ lib::unexpected(Blk_err::Device_error) };
    }

    /* ⑦ 读方向：把数据拷回来 */
    if (!is_write) {
        for (usize i = 0; i < Sector_size; ++i) { rdst[i] = arch::load_u8(g_dma_va + Data_off + i); }
    }
    return lib::Result<lib::Unit, Blk_err>{ lib::Unit{} };
}

} // namespace

bool init() noexcept
{
    for (u64 i = 0; i < Slot_count; ++i) {
        const u64 pa   = Slot_pa0 + i * Slot_stride;
        const u64 base = vm::mmio_kva(pa);

        if (arch::mmio_read32(base + R_magic) != Magic_value) { continue; }   // 不是 virtio-mmio
        ++g_probes;
        /* **必须**是 modern（version 2）：这里的寄存器偏移是 1.0 规范的。
         * legacy（version 1）的布局完全不同，撞上它会静默读错寄存器。 */
        if (arch::mmio_read32(base + R_version) != 2) { continue; }
        if (arch::mmio_read32(base + R_device_id) != Dev_id_block) { continue; }

        g_base = base;

        /* ---- 状态序列（规范 3.1）---- */
        wr(R_status, 0);                                  // reset
        wr(R_status, St_ack);
        wr(R_status, St_ack | St_driver);

        /* 特性协商：v1 **一位都不接受**（最保守）。两个 sel 都读一遍
         * 是规范要求的顺序，避免漏掉高 32 位的协商。 */
        wr(R_dev_feat_sel, 0); (void)rd(R_dev_feat);
        wr(R_dev_feat_sel, 1); (void)rd(R_dev_feat);
        wr(R_drv_feat_sel, 0); wr(R_drv_feat, 0);
        wr(R_drv_feat_sel, 1); wr(R_drv_feat, 0);

        wr(R_status, St_ack | St_driver | St_features_ok);
        if ((rd(R_status) & St_features_ok) == 0) { return false; }   // 设备拒绝了我们的协商

        /* ---- 队列 0 ---- */
        wr(R_queue_sel, 0);
        const u32 qmax = rd(R_queue_num_max);
        if (qmax < Vq_size) { return false; }

        const auto frame = vm::alloc_frame();
        if (!frame.has_value()) { return false; }
        g_dma_pa = frame.value().raw;
        g_dma_va = vm::direct_kva(g_dma_pa);
        arch::zero_page_pa(g_dma_pa);

        wr(R_queue_num, static_cast<u32>(Vq_size));
        const u64 d = g_dma_pa + Desc_off;
        const u64 a = g_dma_pa + Avail_off;
        const u64 u = g_dma_pa + Used_off_aligned;
        wr(R_qdesc_lo,  static_cast<u32>(d));        wr(R_qdesc_hi,  static_cast<u32>(d >> 32));
        wr(R_qavail_lo, static_cast<u32>(a));        wr(R_qavail_hi, static_cast<u32>(a >> 32));
        wr(R_qused_lo,  static_cast<u32>(u));        wr(R_qused_hi,  static_cast<u32>(u >> 32));
        wr(R_queue_ready, 1);

        wr(R_status, St_ack | St_driver | St_features_ok | St_driver_ok);

        /* ---- 容量在 config 空间里（u64，单位 512 字节扇区）---- */
        const u32 lo = rd(R_config);
        const u32 hi = rd(R_config + 4);
        g_cap = (static_cast<u64>(hi) << 32) | lo;

        g_ready = true;
        return true;
    }
    return false;
}

bool present() noexcept { return g_ready; }
u64 capacity_sectors() noexcept { return g_cap; }
u64 probe_count() noexcept { return g_probes; }

lib::Result<lib::Unit, Blk_err> read_sector(u64 lba, void* dst) noexcept
{
    return do_io(false, lba, nullptr, static_cast<lib::u8*>(dst));
}

lib::Result<lib::Unit, Blk_err> write_sector(u64 lba, const void* src) noexcept
{
    return do_io(true, lba, static_cast<const lib::u8*>(src), nullptr);
}

/* ---- 超块 ---- */

lib::Result<Superblock, Blk_err> load_super() noexcept
{
    lib::u8 buf[Sector_size]{};
    const auto r = read_sector(Super_lba, buf);
    if (!r.has_value()) { return lib::Result<Superblock, Blk_err>{ lib::unexpected(r.error()) }; }

    /* 逐字段按**小端**组装 —— 不 cast 结构体指针。
     * （用 `reinterpret_cast` 搬结构体会踩对齐假设，而且 `src/dev/` 的
     *   C4 门禁本来也不允许 —— ADR-0015 把 cast 限死在 `src/arch/`。） */
    Superblock sb{};
    sb.magic      = rd_le32(buf + 0);
    sb.version    = rd_le32(buf + 4);
    sb.boot_count = rd_le64(buf + 8);
    sb.checksum   = rd_le64(buf + 16);

    if (!super_valid(sb)) {
        return lib::Result<Superblock, Blk_err>{ lib::unexpected(Blk_err::Not_ready) };
    }
    return lib::Result<Superblock, Blk_err>{ sb };
}

lib::Result<lib::Unit, Blk_err> store_super(Superblock const& sb) noexcept
{
    lib::u8 buf[Sector_size]{};
    wr_le32(buf + 0, sb.magic);
    wr_le32(buf + 4, sb.version);
    wr_le64(buf + 8, sb.boot_count);
    wr_le64(buf + 16, sb.checksum);
    return write_sector(Super_lba, buf);
}

} // namespace kernel::dev
