#ifndef KERNEL_DEV_BLK_HPP
#define KERNEL_DEV_BLK_HPP

/* dev：块设备（V12）—— **virtio-blk over virtio-mmio**。
 *
 * 传输方式的选择来自 `04-dev` 的 **D13**（QEMU 源码为据）：
 *   "必须走 virtio-mmio 传输 `-device virtio-blk-device`，
 *    `virt` 默认 PCIe 主桥**不使用**。"
 * ⇒ 不需要 PCI 枚举、不需要解析 capability 链、不需要 BAR —— 8 个固定 MMIO 槽位，
 *   靠 MagicValue/Version/DeviceID 探测（D3）。
 *
 * v1 **轮询** used ring 完成，不用中断（D8 的有界轮询）。
 *   PLIC 那一半（D4）留到需要它的地方 —— **本模块不假装已经处理了中断**。*/

#include <kernel/lib/core_result.hpp>
#include <kernel/lib/types.hpp>

namespace kernel::dev {

inline constexpr lib::u64 Sector_size = 512;

enum class Blk_err : lib::u8 {
    No_device,      // 8 个槽位里没有块设备
    Not_ready,      // 初始化没走完
    Timeout,        // 轮询 used ring 超时
    Device_error,   // 设备在状态字节里报了错
    Out_of_range,   // LBA 超出容量
};

/* --- 纯核心（`src/dev/core_blk.cpp`）--- */

inline constexpr lib::u64 Vq_size = 8;          // 队列深度（v1 取小值，够同步请求用）

/* 三段区域的字节偏移（相对整块 DMA 内存的起点）。
 * desc 16 字节对齐、avail 2、used 4 —— 这是 virtio 规范的要求。 */
inline constexpr lib::u64 Desc_off  = 0;
inline constexpr lib::u64 Avail_off = Desc_off + Vq_size * 16;              // 128
inline constexpr lib::u64 Used_off  = Avail_off + 4 + Vq_size * 2 + 2;      // 150（用到末尾）
inline constexpr lib::u64 Vq_bytes  = Used_off + 4 + Vq_size * 8 + 2;       // 226

/* `used` 必须 4 字节对齐 ⇒ 把 `Avail` 段之后补齐 */
inline constexpr lib::u64 Used_off_aligned = (Used_off + 3) & ~3ull;

/* virtio-blk 的请求类型 */
inline constexpr lib::u32 Blk_in  = 0;
inline constexpr lib::u32 Blk_out = 1;

struct Blk_req {
    lib::u32 type = 0;          // F14
    lib::u32 reserved = 0;
    lib::u64 sector = 0;
};

/* 把一段数据编码成 virtio-blk 的请求头。 */
[[nodiscard]] constexpr Blk_req make_req(bool write, lib::u64 sector) noexcept
{
    return Blk_req{ write ? Blk_out : Blk_in, 0, sector };
}

/* `avail->ring[]` 里第 `i` 个槽位的字节偏移。 */
[[nodiscard]] constexpr lib::u64 avail_ring_off(lib::u64 i) noexcept
{
    return Avail_off + 4 + (i % Vq_size) * 2;
}

/* `used->ring[]` 里第 `i` 个槽位的字节偏移（每项是 {id:u32, len:u32}）。 */
[[nodiscard]] constexpr lib::u64 used_ring_off(lib::u64 i) noexcept
{
    return Used_off_aligned + 4 + (i % Vq_size) * 8;
}

/* --- 副作用外壳（`src/dev/virtio_blk.cpp`）--- */

/* 探测 8 个 virtio-mmio 槽位、初始化第一个块设备。 */
[[nodiscard]] bool init() noexcept;
[[nodiscard]] bool present() noexcept;
[[nodiscard]] lib::u64 capacity_sectors() noexcept;
[[nodiscard]] lib::u64 probe_count() noexcept;      // 探测时见过几个 virtio-mmio 槽位

[[nodiscard]] lib::Result<lib::Unit, Blk_err> read_sector(lib::u64 lba, void* dst) noexcept;
[[nodiscard]] lib::Result<lib::Unit, Blk_err> write_sector(lib::u64 lba, const void* src) noexcept;

/* ---- 超块：**持久化的判据** ---- */

inline constexpr lib::u32 Super_magic   = 0x4F53'5631u;   // "OSV1"
inline constexpr lib::u64 Super_lba     = 0;
inline constexpr lib::u32 Super_version = 1;

struct Superblock {
    lib::u32 magic      = 0;    // F14
    lib::u32 version    = 0;
    lib::u64 boot_count = 0;    // 每次成功开机 +1
    lib::u64 checksum   = 0;    // 前三个字段的简单校验
};

[[nodiscard]] constexpr lib::u64 super_checksum(Superblock const& sb) noexcept
{
    return static_cast<lib::u64>(sb.magic) ^
           (static_cast<lib::u64>(sb.version) << 32) ^
           (sb.boot_count * 0x9E37'79B9'7F4A'7C15ull);
}

[[nodiscard]] constexpr bool super_valid(Superblock const& sb) noexcept
{
    return sb.magic == Super_magic && sb.version == Super_version &&
           sb.checksum == super_checksum(sb);
}

[[nodiscard]] lib::Result<Superblock, Blk_err> load_super() noexcept;
[[nodiscard]] lib::Result<lib::Unit, Blk_err> store_super(Superblock const& sb) noexcept;

} // namespace kernel::dev

#endif
