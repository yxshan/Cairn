/**
 * @brief 文件系统内部的归档解析和 RAM 条目接口。
 * @resp 让 fs 的路径操作与对象操作复用后端实现。
 * @nonresp 不定义卷路由、能力授权或用户态错误码。
 * @onfail 后端报告具体 Fs_err，由 fs 与 syscall 各自解释。
 */
#ifndef CAIRN_FS_INTERNAL_HPP
#define CAIRN_FS_INTERNAL_HPP

#include <kernel/fs/fs.hpp>

namespace kernel::fs {

inline constexpr lib::u64 Cpio_header_size = 110;   // 6 + 13*8
inline constexpr lib::u64 Cpio_max_name = Max_path;

/* --- 纯核心（`src/fs/core_cpio.cpp`）--- */

/* 纯粹的解析与判定放在 core 里：它们不碰全局状态，可以单独被门禁与测试扫到。 */

/**
 * @brief 一个 cpio 归档条目在归档里的位置与元数据（不含内容）。
 * @invariant `next_offset == 0` 表示这是 TRAILER：它之后没有条目了。
 */
struct Cpio_entry {
    lib::u64 data_offset = 0;    // F14：内容在归档里的偏移
    lib::u64 data_size   = 0;
    lib::u64 next_offset = 0;    // 下一条目的偏移；0 表示这是 TRAILER（结束）
    lib::u64 name_offset = 0;
    lib::u64 name_size   = 0;    // 含结尾 NUL
    lib::u32 mode        = 0;    // 低 16 位是权限；0o100000 是普通文件
    lib::u32 mtime       = 0;    // 归档头里的 mtime（newc 布局的第 5 个字段）
};

/** @brief 解析 `off` 处的一个条目。全程边界检查（归档是内嵌的，但仍然不信任它的数字）。 */
[[nodiscard]] lib::Result<Cpio_entry, Fs_err>
parse_cpio_entry(lib::Span<const lib::u8> img, lib::u64 off) noexcept;

/** @brief 条目名是否等于 `path`（逐字节比较，条目名末尾的 NUL 不算）。 */
[[nodiscard]] bool cpio_name_eq(lib::Span<const lib::u8> img, Cpio_entry const& e,
                                const char* path) noexcept;

/** @brief 普通文件？（`mode` 的高位是 `0o100000`） */
[[nodiscard]] constexpr bool cpio_is_regular(lib::u32 mode) noexcept
{
    return (mode & 0o170000u) == 0o100000u;
}

//  ---- 可写覆盖层（RAM overlay）----
//
// 32 个条目，每个最多 4 页（16 KiB）数据，数据取自 fs 自己的静态池
// （不从页分配器取：这样"写失败"永远只可能是容量或权利原因，不会中途
// 因为缺帧而留下半个文件）。
//
// 已知限制：覆盖层是内存态，同一次启动内可见，重启即消失；它只服务
// "在根目录（或某个已有目录）里新写一个普通文件"这一种形状，
// 不做子目录、不做符号链接、不做元数据（属主、时间戳）的持久化。
//
// 条目编号用 `Overlay_tag` 标出，与归档偏移区分开 —— 归档偏移是小的
// 递增值，最高位永远为 0。

inline constexpr lib::u64 Overlay_tag   = 1ull << 63;
inline constexpr lib::u64 Max_overlay   = 32;
inline constexpr lib::u64 Overlay_pages = 4;
inline constexpr lib::u64 Overlay_page_size = 4096;
inline constexpr lib::u64 Overlay_max_size  = Overlay_pages * Overlay_page_size;
inline constexpr lib::u32 Overlay_file_mode = 0o100644;

/** @brief 创建时的固定掩码。`umask`(166) 在本内核里是范围外，所以没有用户可设的掩码。 */
inline constexpr lib::u32 Fixed_umask = 0o022;

/**
 * @brief 覆盖层条目的元数据快照。
 * @invariant `used == false` 时其余字段无意义。
 */
struct Overlay_info {
    bool      used  = false;   // F14
    bool      is_dir = false;
    lib::u64  size  = 0;
    lib::u32  mode  = 0;
    lib::u32  mtime = 0;
};

/** @brief 条目编号是否指向覆盖层（而不是归档偏移）。 */
[[nodiscard]] bool overlay_is(lib::u64 entry) noexcept;

/** @brief 按绝对路径取覆盖层条目的编号；不存在时返回 `No_entry`。
 * 与 `open` 的区别：它不看归档，调用方用它判断"这个名字是新建的吗"。 */
[[nodiscard]] lib::Result<lib::u64, Fs_err> overlay_open(const char* path) noexcept;

/** @brief 覆盖层条目的内容视图（失败返回空 Span）。 */
[[nodiscard]] lib::Span<const lib::u8> overlay_span(lib::u64 entry) noexcept;

/** @brief 按条目编号查覆盖层条目的元数据（归档条目返回 false）。 */
[[nodiscard]] bool overlay_info(lib::u64 entry, Overlay_info* out) noexcept;

/** @brief 从覆盖层条目读字节，语义与 `read_at` 相同。 */
[[nodiscard]] lib::Result<lib::usize, Fs_err>
overlay_read_at(lib::u64 entry, lib::u64 off, void* dst, lib::usize n) noexcept;

/** @brief 新建 RAM 条目。调用方负责检查卷与名字冲突。表满返回 `No_space`。 */
[[nodiscard]] lib::Result<lib::u64, Fs_err>
overlay_create(const char* path, lib::u32 mode, lib::u32 now) noexcept;

/** @brief 从 `off` 写最多 `n` 字节；返回实际写入的字节数。
 *
 * 超出 `Overlay_max_size` 时整体失败（返回 `Too_big`）并且不改变
 * 文件的任何字节 —— 这是"失败路径不得改变状态"的落点。
 * `off` 落在文件末尾之后时，中间的空洞填 0。 */
[[nodiscard]] lib::Result<lib::usize, Fs_err>
overlay_write(lib::u64 entry, lib::u64 off, const void* src, lib::usize n) noexcept;

/** @brief 记下修改时间（秒）。时间戳由 syscall 层取好传进来：本模块不做时钟访问。 */
[[nodiscard]] lib::Result<lib::Unit, Fs_err> overlay_set_mtime(lib::u64 entry, lib::u32 now) noexcept;

/** @brief 把大小截成 0（数据缓冲留着复用）。 */
[[nodiscard]] lib::Result<lib::Unit, Fs_err> overlay_truncate(lib::u64 entry) noexcept;

/** @brief 把大小改成 `size`：变大时新区域填 0，变小时丢弃尾部字节。 */
[[nodiscard]] lib::Result<lib::Unit, Fs_err> overlay_set_size(lib::u64 entry, lib::u64 size) noexcept;

//  ---- 覆盖层里的目录（`mkdirat` 的落点）----
//
// 归档的目录是由名字导出的（没有 `/bin` 这一条）。覆盖层需要一个显式的
// 目录条目，否则 `mkdirat` 造出来的名字只是个零长度文件，"是目录吗"这个问题
// 就答不对，`chdir` 与 `unlinkat` 的失败路径也就没东西可判。
[[nodiscard]] bool overlay_is_dir(const char* path) noexcept;

/** @brief 建一个目录条目（`is_dir = true`，没有内容）。已存在同名条目返回 `Exists`。
 * `mode` 只取低 12 位权限，并按固定掩码削减。 */
[[nodiscard]] lib::Result<lib::u64, Fs_err>
overlay_mkdir(const char* path, lib::u32 mode, lib::u32 now) noexcept;

/** @brief 删掉一个覆盖层条目（文件或目录）。不存在返回 `No_entry`。 */
[[nodiscard]] lib::Result<lib::Unit, Fs_err> overlay_unlink(const char* path) noexcept;

/** @brief 改一个覆盖层条目的名字。目录不搬（子项的名字会失配） 返回 `Is_dir`；
 * 目标名已被占用返回 `Exists`。 */
[[nodiscard]] lib::Result<lib::Unit, Fs_err>
overlay_rename(const char* from, const char* to) noexcept;

/** @brief 覆盖层里显式建过的目录：第 `n` 个的名字（与 `overlay_name_at` 同口径）。 */
[[nodiscard]] bool overlay_dir_path(lib::u64 entry, char* out, lib::usize cap) noexcept;
[[nodiscard]] bool overlay_hold_file(lib::u64 entry) noexcept;
void overlay_drop_file(lib::u64 entry) noexcept;
[[nodiscard]] bool overlay_linked(lib::u64 entry) noexcept;

/** @brief 重建整张表（进程表复位时调用，避免上一轮的条目漏到下一轮）。 */
void overlay_reset() noexcept;

/** @brief 诊断：覆盖层自 0 起的条目数与第 `n` 个条目的名字。 */
[[nodiscard]] lib::u64 overlay_total() noexcept;
[[nodiscard]] bool overlay_name_at(lib::u64 n, char* out, lib::usize cap) noexcept;

} // namespace kernel::fs

#endif
