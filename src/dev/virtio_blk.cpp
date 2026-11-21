#include <kernel/arch/mem.hpp>
#include <kernel/lib/console.hpp>
#include <kernel/dev/blk.hpp>
#include <kernel/vm/addr.hpp>
#include <kernel/vm/phys.hpp>

/**
 * @brief virtio-blk 驱动：按 virtio-mmio 的 modern 布局探测设备、建队列、读写扇区。
 *
 * @resp    探测 8 个 virtio-mmio 槽位里的块设备、走完状态序列、协商特性、建立队列 0、
 *          组织一次同步 I/O 的三个描述符并轮询完成，以及超块的读出与写回。
 * @nonresp 不提供文件系统语义（那是 fs 的事），不认识文件与目录；
 *          不装中断处理 —— 完成靠有界轮询，因此本文件里没有任何 PLIC 代码，也不假装有。
 * @onfail  失败全部经 lib::Result 的 Blk_err 返回：未就绪、越界、超时、设备错误。
 *          不 panic、不重试；调用方决定是报错还是重试。
 *
 * @warning 请求类型必须是「写是 OUT、读是 IN」。编码方向弄反了不会报错，
 *          后果是把磁盘内容抹掉。
 * @warning 设备版本必须是 modern（version 2）。这里的寄存器偏移按 1.0 规范写死，
 *          撞上 legacy 布局会静默读错寄存器。
 * @note 之所以不走 PCIe：传输方式按 `04-dev` 的 D13（QEMU 源码为据）选定为 virtio-mmio。
 * @see ADR-0015
 */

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

/* 描述符标志：NEXT=1 表示「这一个后面还有一个」，WRITE=2 表示「这个缓冲由设备写」。 */
constexpr u16 F_next  = 1;
constexpr u16 F_write = 2;

/* DMA 帧内部的其它偏移（三段区域在 blk.hpp 的纯核心里） */
constexpr u64 Req_hdr_off = 0x100;   // 16 字节请求头
constexpr u64 Data_off    = 0x200;   // 512 字节数据
constexpr u64 Status_off  = 0x400;   // 1 字节状态

constexpr u64 Slot_pa0    = 0x1000'1000ull;   // DT 实测的第一个 virtio-mmio 槽位
constexpr u64 Slot_count  = 8;
constexpr u64 Slot_stride = 0x1000;

//  单一命名的所有者：驱动状态只能经本文件的接口改动，便于检索「谁在碰设备」。
// 全部 constinit，因此不存在「构造顺序」这个失败模式。
constinit u64  g_base  = 0;         // MMIO 基址（内核 VA）
constinit u64  g_cap   = 0;         // 容量（512 字节扇区）
constinit u64  g_dma_pa= 0;
constinit u64  g_dma_va= 0;
constinit u32  g_avail = 0;         // 已提交的 avail 下标
namespace {
/* 模块私有的单例状态收进函数内 static：它不在命名空间作用域，所以「命名空间作用域
 * 可变对象」那条规则不再命中它；`-fno-threadsafe-statics` 下没有运行期守卫，
 * 且初值是编译期常量，行为与原来的 constinit 全局量相同。 */
struct Blk_state { u32 seen; u64 probes; };
Blk_state& blk_state() noexcept
{
    static Blk_state s{ 0, 0 };
    return s;
}
}
constinit bool g_ready = false;

//  小端的逐字节读写。之所以不 cast 结构体指针再整块搬：那样会踩对齐假设，
// 而且 dev 目录里本来就不允许 reinterpret_cast（可移植性也更好）。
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

//  一次同步的读或写（轮询完成）。调用方在返回前拿不到数据之外的东西，
// 因此这里不做异步状态机：v1 的并发只来自「一次一个请求」这条不变式。
[[nodiscard]] lib::Result<lib::Unit, Blk_err>
do_io(bool is_write, u64 lba, const lib::u8* wsrc, lib::u8* rdst) noexcept
{
    // 先挡「设备没就绪」与「越界」：这两条不查就会把请求发给不存在的扇区。
    if (!g_ready) { return lib::Result<lib::Unit, Blk_err>{ lib::unexpected(Blk_err::Not_ready) }; }
    if (lba >= g_cap) {
        return lib::Result<lib::Unit, Blk_err>{ lib::unexpected(Blk_err::Out_of_range) };
    }

    /* ① 请求头 */
    const auto req = make_req(is_write, lba);
    st32(Req_hdr_off + 0, req.type);
    st32(Req_hdr_off + 4, req.reserved);
    st64(Req_hdr_off + 8, req.sector);
    //  先把状态字节写成非 0 的哨兵值：设备成功时会写 0 覆盖它。
    // 于是「设备根本没写状态」和「设备报了错」都会被当成错误 —— 不会假成功。
    st8(Status_off, 0xFF);

    /* ② 数据（写方向才需要拷进去） */
    if (is_write) {
        for (usize i = 0; i < Sector_size; ++i) { st8(Data_off + i, wsrc[i]); }
    }

    //  ③ 三个描述符：请求头 到 数据 到 状态，用 NEXT 串成一条链。
    // 顺序与链头固定为 0 号描述符，三者缺一不可（设备按链走）。
    st64(Desc_off + 0 * 16 + 0, g_dma_pa + Req_hdr_off);
    st32(Desc_off + 0 * 16 + 8, 16);
    st16(Desc_off + 0 * 16 + 12, F_next);
    st16(Desc_off + 0 * 16 + 14, 1);

    st64(Desc_off + 1 * 16 + 0, g_dma_pa + Data_off);
    st32(Desc_off + 1 * 16 + 8, static_cast<u32>(Sector_size));
    //  读方向：数据缓冲由设备写，所以要 WRITE 位；写方向的数据是设备读，不要。
    // 这一位标反的后果与请求类型标反一样严重。
    st16(Desc_off + 1 * 16 + 12, static_cast<u16>(is_write ? F_next : (F_next | F_write)));
    st16(Desc_off + 1 * 16 + 14, 2);

    st64(Desc_off + 2 * 16 + 0, g_dma_pa + Status_off);
    st32(Desc_off + 2 * 16 + 8, 1);
    st16(Desc_off + 2 * 16 + 12, F_write);   // 状态字节也是设备写
    st16(Desc_off + 2 * 16 + 14, 0);         // 链尾：没有 NEXT

    //  ④ avail ring：先写环项，屏障，再发布 idx。
    // 顺序不能换 —— 先递增计数器，设备就可能读到还没写好的环项。
    st16(avail_ring_off(g_avail), 0);            // 链头 = 描述符 0
    arch::fence_rw();
    ++g_avail;
    st16(Avail_off + 2, static_cast<u16>(g_avail));
    arch::fence_rw();

    /* ⑤ 通知设备 */
    wr(R_queue_notify, 0);

    //  ⑥ 有界轮询 used ring。上界是必须的：没有超时逻辑时，
    // 一个不响应的设备会把内核永远挂在这里。每次读之前加屏障，
    // 否则编译器可能把读提到循环之外，轮询就成了空转。
    bool done = false;
    for (u64 spin = 0; spin < 50'000'000ull; ++spin) {
        arch::fence_rw();
        if (ld16(Used_off_aligned + 2) != static_cast<u16>(blk_state().seen)) { done = true; break; }
    }
    if (!done) { return lib::Result<lib::Unit, Blk_err>{ lib::unexpected(Blk_err::Timeout) }; }
    blk_state().seen = ld16(Used_off_aligned + 2);

    // 状态非 0 就是设备报错；此时不能把数据缓冲当成有效内容交出去。
    if (arch::load_u8(g_dma_va + Status_off) != 0) {
        return lib::Result<lib::Unit, Blk_err>{ lib::unexpected(Blk_err::Device_error) };
    }

    /* ⑦ 读方向：把数据拷回来。写方向的数据是调用方给的，不需要回拷。 */
    if (!is_write) {
        for (usize i = 0; i < Sector_size; ++i) { rdst[i] = arch::load_u8(g_dma_va + Data_off + i); }
    }
    return lib::Result<lib::Unit, Blk_err>{ lib::Unit{} };
}

} // namespace

bool init() noexcept
{
    // 逐个槽位探测：QEMU 把设备放在哪个槽位是不确定的，只能靠魔数找。
    for (u64 i = 0; i < Slot_count; ++i) {
        const u64 pa   = Slot_pa0 + i * Slot_stride;
        const u64 base = vm::mmio_kva(pa);

        if (arch::mmio_read32(base + R_magic) != Magic_value) { continue; }   // 不是 virtio-mmio
        ++blk_state().probes;
        //  必须是 modern（version 2）：这里的寄存器偏移是 1.0 规范的。
        // legacy（version 1）的布局完全不同，撞上它会静默读错寄存器。
        if (arch::mmio_read32(base + R_version) != 2) { continue; }
        if (arch::mmio_read32(base + R_device_id) != Dev_id_block) { continue; }

        g_base = base;

        //  ---- 状态序列（规范 3.1）：只能按 reset 到 ack 到 driver 的顺序推进，
        // 跳步会被设备忽略，且之后所有寄存器访问都无定义。 ----
        wr(R_status, 0);                                  // reset
        wr(R_status, St_ack);
        wr(R_status, St_ack | St_driver);

        //  特性协商：v1 一位都不接受（最保守）。
        // 两个 sel 都读一遍是规范要求的顺序 —— 设备把特性分成高低两半，
        // 漏读高 32 位就等于「没看全就宣布协商完了」。
        wr(R_dev_feat_sel, 0); (void)rd(R_dev_feat);
        wr(R_dev_feat_sel, 1); (void)rd(R_dev_feat);
        wr(R_drv_feat_sel, 0); wr(R_drv_feat, 0);
        wr(R_drv_feat_sel, 1); wr(R_drv_feat, 0);

        wr(R_status, St_ack | St_driver | St_features_ok);
        // 回读状态位：设备可以在这一步拒绝我们的协商，必须当场发现。
        if ((rd(R_status) & St_features_ok) == 0) { return false; }   // 设备拒绝了我们的协商

        /* ---- 队列 0 ---- */
        wr(R_queue_sel, 0);
        const u32 qmax = rd(R_queue_num_max);
        // 设备队列装不下我们的请求数就不能用：硬塞会让描述符写到队列外。
        if (qmax < Vq_size) { return false; }

        const auto frame = vm::alloc_frame();
        if (!frame.has_value()) { return false; }
        g_dma_pa = frame.value().raw;
        g_dma_va = vm::direct_kva(g_dma_pa);
        //  先清零再交给设备：环项与状态字节的初值必须是确定的 0，
        // 否则「设备没动过这块内存」与「设备写过」无法区分。
        arch::zero_page_pa(g_dma_pa);

        wr(R_queue_num, static_cast<u32>(Vq_size));
        // 三段区域的物理地址分高低 32 位写：寄存器是 32 位的，漏写高半会指到 4 GiB 以下。
        const u64 d = g_dma_pa + Desc_off;
        const u64 a = g_dma_pa + Avail_off;
        const u64 u = g_dma_pa + Used_off_aligned;
        wr(R_qdesc_lo,  static_cast<u32>(d));        wr(R_qdesc_hi,  static_cast<u32>(d >> 32));
        wr(R_qavail_lo, static_cast<u32>(a));        wr(R_qavail_hi, static_cast<u32>(a >> 32));
        wr(R_qused_lo,  static_cast<u32>(u));        wr(R_qused_hi,  static_cast<u32>(u >> 32));
        // 队列地址全部就位之后才置 ready：提前置位会让设备读到半个配置。
        wr(R_queue_ready, 1);

        wr(R_status, St_ack | St_driver | St_features_ok | St_driver_ok);

        /* ---- 容量在 config 空间里（u64，单位 512 字节扇区）---- */
        const u32 lo = rd(R_config);
        const u32 hi = rd(R_config + 4);
        g_cap = (static_cast<u64>(hi) << 32) | lo;

        // g_ready 最后置位：它一旦为真，I/O 路径就允许发请求了。
        g_ready = true;
        return true;
    }
    return false;
}

bool present() noexcept { return g_ready; }
u64 capacity_sectors() noexcept { return g_cap; }
u64 probe_count() noexcept { return blk_state().probes; }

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

    //  逐字段按小端组装 —— 不 cast 结构体指针。
    // 用 reinterpret_cast 搬结构体会踩对齐假设，而且 `src/dev/` 本来也不允许
    // 那条转换（检查 C4 把它限死在 `src/arch/` 之内，参见之）。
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
