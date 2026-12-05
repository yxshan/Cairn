#ifndef KERNEL_DEV_BLK_HPP
#define KERNEL_DEV_BLK_HPP

/**
 * @brief dev：块设备（virtio-blk over virtio-mmio）。
 *
 * @resp    探测 8 个 virtio-mmio 槽位、初始化第一个块设备、按扇区读写、上报容量，
 *          以及超块（boot_count 的持久化载体）的读写与校验。
 * @nonresp 不解析文件系统（那是 `fs` 的事）、不分配缓冲区、不做块缓存，
 *          也不处理中断 —— v1 是轮询。
 * @onfail  失败一律返回 `Blk_err`：设备不存在、未就绪、轮询超时、设备报错、LBA 越界。
 *          翻译成 errno 与上报由调用方负责，本模块不 panic。
 *
 * @note 传输方式的选择来自 `04-dev` 的 D13（以 QEMU 源码为据）：必须走 virtio-mmio
 *       传输 `-device virtio-blk-device`，`virt` 默认的 PCIe 主桥不使用。
 *       因此不需要 PCI 枚举、不需要解析 capability 链、不需要 BAR —— 8 个固定 MMIO
 *       槽位，靠 MagicValue/Version/DeviceID 探测即可（参见 D3）。
 * @note v1 轮询 used ring 完成，不用中断（参见 D8 的有界轮询）。PLIC 那一半
 *       （参见 D4）留到需要它的地方 —— 本模块不假装已经处理了中断。
 */

#include <kernel/lib/core_result.hpp>
#include <kernel/lib/types.hpp>

namespace kernel::dev {

inline constexpr lib::u64 Sector_size = 512;

/**
 * @brief 块设备操作的失败原因。
 * @note 每一种都对应一个明确的调用方动作，所以不合并成一个 "Error"。
 */
enum class Blk_err : lib::u8 {
    No_device,      // 8 个槽位里没有块设备
    Not_ready,      // 初始化没走完
    Timeout,        // 轮询 used ring 超时
    Device_error,   // 设备在状态字节里报了错
    Out_of_range,   // LBA 超出容量
    Unsupported,    // 设备未协商刷新特性
};

/* --- 纯核心（`src/dev/core_blk.cpp`）--- */

inline constexpr lib::u64 Vq_size = 8;          // 队列深度（v1 取小值，够同步请求用）

//  三段区域的字节偏移（相对整块 DMA 内存的起点）。
// desc 16 字节对齐、avail 2、used 4 —— 这是 virtio 规范的要求。
inline constexpr lib::u64 Desc_off  = 0;
inline constexpr lib::u64 Avail_off = Desc_off + Vq_size * 16;              // 128
inline constexpr lib::u64 Used_off  = Avail_off + 4 + Vq_size * 2 + 2;      // 150（用到末尾）
inline constexpr lib::u64 Vq_bytes  = Used_off + 4 + Vq_size * 8 + 2;       // 226

/* `used` 段必须 4 字节对齐，所以要把 `Avail` 段之后补齐 */
inline constexpr lib::u64 Used_off_aligned = (Used_off + 3) & ~3ull;

/* virtio-blk 的请求类型 */
inline constexpr lib::u32 Blk_in  = 0;
inline constexpr lib::u32 Blk_out = 1;
inline constexpr lib::u32 Blk_flush = 4;

/**
 * @brief virtio-blk 的请求头（扇区号与方向）。
 * @invariant 字段顺序与设备约定的线上布局一一对应，不能重排或补字段。
 */
struct Blk_req {
    lib::u32 type = 0;          // 默认初始化（参见 F14）
    lib::u32 reserved = 0;
    lib::u64 sector = 0;
};

/**
 * @brief 把一次读写编码成 virtio-blk 的请求头。
 * @param[in] write   true 表示写（Blk_out），false 表示读（Blk_in）。
 * @param[in] sector  起始 LBA。
 * @return 填好的请求头；`reserved` 恒为 0（设备要求）。
 */
[[nodiscard]] constexpr Blk_req make_req(bool write, lib::u64 sector) noexcept
{
    return Blk_req{ write ? Blk_out : Blk_in, 0, sector };
}

/**
 * @brief `avail->ring[]` 里第 `i` 个槽位的字节偏移。
 * @param[in] i 环上的序号。
 * @return 相对 DMA 内存起点的偏移。
 * @note 环是环形的，所以下标要对队列深度取模：调用方递进的序号可以一直加下去，
 *       由这里折回环内。
 */
[[nodiscard]] constexpr lib::u64 avail_ring_off(lib::u64 i) noexcept
{
    return Avail_off + 4 + (i % Vq_size) * 2;
}

/**
 * @brief `used->ring[]` 里第 `i` 个槽位的字节偏移（每项是 {id:u32, len:u32}）。
 * @param[in] i 环上的序号。
 * @return 相对 DMA 内存起点的偏移。
 * @note 取模的理由同 `avail_ring_off`；基址用补齐后的 `Used_off_aligned`，
 *       因为设备是按对齐后的实际地址去写 used 环的。
 */
[[nodiscard]] constexpr lib::u64 used_ring_off(lib::u64 i) noexcept
{
    return Used_off_aligned + 4 + (i % Vq_size) * 8;
}

/* --- 副作用外壳（`src/dev/virtio_blk.cpp`）--- */

/* 探测 8 个 virtio-mmio 槽位、初始化第一个块设备。 */
[[nodiscard]] bool init() noexcept;
[[nodiscard]] bool present() noexcept;
[[nodiscard]] bool flush_supported() noexcept;
[[nodiscard]] lib::u64 capacity_sectors() noexcept;
[[nodiscard]] lib::u64 probe_count() noexcept;      // 探测时见过几个 virtio-mmio 槽位

/**
 * @brief 读 / 写一个扇区。
 * @param[in]  lba 逻辑扇区号（0 基）。
 * @param[out] dst 读入 512 字节的目标缓冲（写时为 `src`）。
 * @param[in]  src 写出的 512 字节来源缓冲。
 * @return 成功返回 `Unit`；失败返回对应的 `Blk_err`。
 * @pre   `init()` 已经成功过一次，否则得到 `Not_ready`。
 * @post  成功时 DMA 缓冲区已完成一次往返，调用方可以立刻读走数据。
 * @warning 缓冲区必须覆盖整扇区：本接口不接受非 512 字节的请求 —— 更短会读到
 *          相邻扇区的数据，更长则会越界写。
 */
[[nodiscard]] lib::Result<lib::Unit, Blk_err> read_sector(lib::u64 lba, void* dst) noexcept;
[[nodiscard]] lib::Result<lib::Unit, Blk_err> write_sector(lib::u64 lba, const void* src) noexcept;

/**
 * @brief 刷新此前已完成的扇区写入，等待设备确认。
 * @pre 调用方须持有块设备写权威。请求与扇区 I/O 串行。
 * @return 设备接受并完成刷新时返回 Unit。未协商 FLUSH 返回 Unsupported。
 * @note 扇区写成功只表示 I/O 完成。设备以报告错误或超时结束时，持久化结果未知。
 *       超时后队列停用，DMA 帧保留至重启，避免迟到的完成被误认成后续请求。
 */
[[nodiscard]] lib::Result<lib::Unit, Blk_err> flush() noexcept;

/* ---- 超块：持久化的判据 ---- */

inline constexpr lib::u32 Super_magic   = 0x4F53'5631u;   // "OSV1"
inline constexpr lib::u64 Super_lba     = 0;
inline constexpr lib::u32 Super_version = 1;

/**
 * @brief 超块：放在 LBA 0 的持久化记录。
 * @invariant `checksum` 恒等于 `super_checksum(*this)`，否则 `super_valid` 判为无效。
 */
struct Superblock {
    lib::u32 magic      = 0;    // 默认初始化（参见 F14）
    lib::u32 version    = 0;
    lib::u64 boot_count = 0;    // 每次成功开机 +1
    lib::u64 checksum   = 0;    // 前三个字段的简单校验
};

/**
 * @brief 由超块的三个字段算出校验和。
 * @param[in] sb 超块。
 * @return 校验值。
 * @note 这是简单校验而不是加密哈希：目的是发现"未初始化/被截断/写坏"的超块，
 *       而不是防篡改（本项目的威胁模型里没有对手能拿到块设备）。
 * @note 乘数是一个非平凡的奇数常量：让 boot_count 的每一位都参与进校验和，
 *       避免"改了几个字节而校验和不变"。
 */
[[nodiscard]] constexpr lib::u64 super_checksum(Superblock const& sb) noexcept
{
    return static_cast<lib::u64>(sb.magic) ^
           (static_cast<lib::u64>(sb.version) << 32) ^
           (sb.boot_count * 0x9E37'79B9'7F4A'7C15ull);
}

/**
 * @brief 超块是否可信。
 * @param[in] sb 待检查的超块。
 * @return 魔数、版本、校验和三项都成立时返回 true。
 * @note 三项都要查：只看魔数会把碰巧开头四个字节相同的随机数据当成有效超块，
 *       于是把一个没初始化的磁盘当成"已经格式化过"。
 */
[[nodiscard]] constexpr bool super_valid(Superblock const& sb) noexcept
{
    return sb.magic == Super_magic && sb.version == Super_version &&
           sb.checksum == super_checksum(sb);
}

/**
 * @brief 从设备读回超块 / 把超块写回设备。
 * @param[in] sb 要写入的超块（调用方负责先填好 `checksum`）。
 * @return 成功时返回超块或 `Unit`；失败返回 `Blk_err`。
 * @note 读回时不替调用方判定有效性：`super_valid` 是单独的谓词，
 *       因为"读到了"和"读到了可信的内容"是两件不同的事。
 */
[[nodiscard]] lib::Result<Superblock, Blk_err> load_super() noexcept;
[[nodiscard]] lib::Result<lib::Unit, Blk_err> store_super(Superblock const& sb) noexcept;

} // namespace kernel::dev

#endif
