#ifndef KERNEL_FS_FS_HPP
#define KERNEL_FS_FS_HPP

/**
 * @brief fs：initramfs —— 只读的 CPIO 归档，加一层可写的 RAM 覆盖层（参见 V11、V14）。
 *
 * 格式是 CPIO newc —— Linux initramfs 用的那个。选它是因为所有字段都是
 * 8 位十六进制 ASCII：不用处理字节序，而且它是真实世界在用的格式。
 *
 * 零拷贝：归档里的文件内容不复制，`read_at` 直接从归档里搬字节。
 * 归档本身在内核镜像里（`.initramfs` 段），由 `arch::initramfs_begin/size` 给出。
 *
 * 归档本身永远只读（它就在内核镜像里，改它等于改代码段）。可写性来自
 * 一层 RAM 覆盖层：`overlay_create` 建条目、`overlay_write` 写字节，
 * 查找顺序是先覆盖层、后归档，同名时覆盖层胜出。
 *
 * @resp 归档的解析与读取、覆盖层条目的生命周期、按路径的查找与目录视图。
 * @nonresp 能力（fd 到权利的映射）由 syscall 层决定；本模块只报"有没有这个对象"，
 *          不判断调用者是否有权写它。
 * @onfail 查找失败返回 `Fs_err`，由调用方翻译成 errno。
 * @see docs/adr/0014-Dir的派生基线.md
 */

#include <kernel/cap/space.hpp>
#include <kernel/lib/core_cap.hpp>
#include <kernel/lib/core_result.hpp>
#include <kernel/lib/core_span.hpp>
#include <kernel/lib/types.hpp>

namespace kernel::fs {

/** @brief `File` 对象类型（带权利类型之一，参见 S3.7.2）。
 *
 * 用户拿到的 fd 不是内核里另开的一张表，而是一个能力的视图：`openat` 铸造一个
 * `File` 能力，fd 只是它的编号。于是 `close` 等于释放能力、fd 传递等于 `Transfer` 闸门。
 *
 * 6 个权利的分工：`Read`/`Write` 管数据，`Seek` 管偏移，`GetAttr` 管元数据
 * （`fstat`），`Execute` 管把它交给 `execve`，`Truncate` 管把它清空。
 * 派生上限见 fs.hpp 的 `Dir_obj` 与 `openat` 的实现。 */
struct File_obj {
    enum class R : lib::u16 {
        Read = 1, Seek = 2, GetAttr = 4, Execute = 8, Write = 16, Truncate = 32,
    };

    struct Spec {
        lib::u16 mask = 0;   // F14
    };

    static constexpr Spec full() noexcept { return Spec{ 0x3F }; }
    static constexpr Spec only(R r) noexcept { return Spec{ static_cast<lib::u16>(r) }; }
    static constexpr Spec intersect(Spec a, Spec b) noexcept
    {
        return Spec{ static_cast<lib::u16>(a.mask & b.mask) };
    }
    static constexpr bool permits(Spec s, R r) noexcept
    {
        return (s.mask & static_cast<lib::u16>(r)) != 0;
    }

    static constexpr kernel::cap::Kind kind = kernel::cap::Kind::File;

    struct CapFactory {
        template <lib::GenericSet G, auto S>
        [[nodiscard]] static constexpr lib::Cap<File_obj, G, S>
        make(lib::Slot_id id, kernel::cap::Mint_token const&) noexcept
        {
            return lib::Cap<File_obj, G, S>{ id };
        }
    };
};

/** @brief `Dir` 对象类型（7 个权利，参见 S3.7.2）。
 *
 * 三个容易混的权利：
 *   - `Lookup`：按名字在本目录里找到一个对象（只读打开与元数据查询都靠它）；
 *   - `Create`：在本目录里新增一个名字；
 *   - `Write`：本目录里已存在的对象可以被写（截断与追加也归它）。
 * 分开的理由是"新增名字"与"改写既有内容"是两种不同的授权，合成一个会让
 * 只读打开变成提权口子。
 * @see docs/adr/0014-Dir的派生基线.md */
struct Dir_obj {
    enum class R : lib::u16 {
        Lookup = 1, Read = 2, Create = 4, Unlink = 8, Write = 16,
        RenameSource = 32, RenameTarget = 64,
    };

    struct Spec {
        lib::u16 mask = 0;   // F14
    };

    static constexpr Spec full() noexcept { return Spec{ 0x7F }; }
    static constexpr Spec only(R r) noexcept { return Spec{ static_cast<lib::u16>(r) }; }
    static constexpr Spec intersect(Spec a, Spec b) noexcept
    {
        return Spec{ static_cast<lib::u16>(a.mask & b.mask) };
    }
    static constexpr bool permits(Spec s, R r) noexcept
    {
        return (s.mask & static_cast<lib::u16>(r)) != 0;
    }

    static constexpr kernel::cap::Kind kind = kernel::cap::Kind::Dir;

    struct CapFactory {
        template <lib::GenericSet G, auto S>
        [[nodiscard]] static constexpr lib::Cap<Dir_obj, G, S>
        make(lib::Slot_id id, kernel::cap::Mint_token const&) noexcept
        {
            return lib::Cap<Dir_obj, G, S>{ id };
        }
    };
};

/**
 * @brief 文件系统操作的失败原因。
 * @note 条目按"调用方要做什么"细分，而不是合并成一个大类：`No_entry` 要回 ENOENT、
 *       `Exists` 要回 EEXIST、`No_space` 要回 ENOSPC，合成一个就没法翻译 errno。
 */
enum class Fs_err : lib::u8 {
    Bad_magic,       // 不是 "070701"
    Truncated,       // 归档在条目中间就断了
    Name_too_long,   // 名字段长度不合理
    No_entry,        // 路径不存在
    Not_a_file,      // 是目录或其它非普通文件
    Not_mounted,     // 还没 mount
    Bad_offset,      // 读位置越界
    No_space,        // 覆盖层的 32 个条目用完了
    Too_big,         // 超出每文件 16 KiB 的上限
    Is_dir,          // 目标是一个目录，不能当文件写
    Exists,          // 目标名字已经被占用（`mkdirat`/`renameat2` 的失败路径）
};

inline constexpr lib::u64 Cpio_header_size = 110;   // 6 + 13*8
inline constexpr lib::u64 Cpio_max_name    = 256;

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

/* --- 副作用外壳（`src/fs/fs.cpp`）--- */

/**
 * @brief 装载一个归档：把整份 initramfs 交给本模块解析。
 * @param[in] archive 归档字节的只读视图（内核镜像里的 `.initramfs` 段）。
 * @post 解析成功时 `mounted()` 为真、条目数可用；解析失败时保持"未装载"。
 * @note 实现先置"未装载"再解析：中途失败时状态必须落在未装载，
 *       而不是留在上一次的旧镜像上。
 */
void mount(lib::Span<const lib::u8> archive) noexcept;
[[nodiscard]] bool    mounted() noexcept;          // 是否已有一个解析成功的归档
[[nodiscard]] lib::usize entry_count() noexcept;   // 归档顶层条目数（诊断用）

/** @brief 按绝对路径打开；返回可用来 `size_of`/`read_at` 的条目编号。
 *
 * 后置：覆盖层里同名条目优先。返回值可能带上 `Overlay_tag` 位
 * （见 `overlay_is`），调用方不要自己解析它的数值含义，只用
 * `size_of`/`read_at`/`entry_span` 这些入口。 */
[[nodiscard]] lib::Result<lib::u64, Fs_err> open(const char* path) noexcept;

// 在首次安装 OFD 时保留一份普通文件引用，最后一份 OFD 引用释放时归还。
// 名字解除链接后，身份和内容仍有效，直到该文件的最后一份打开描述回收。
[[nodiscard]] bool hold_file(lib::u64 entry) noexcept;
void drop_file(lib::u64 entry) noexcept;
[[nodiscard]] lib::u64 file_links(lib::u64 entry) noexcept;

/**
 * @brief 条目的大小（字节）。
 * @param[in] entry `open` 或 `overlay_open` 给出的条目编号。
 * @return 成功返回字节数；条目不存在返回 `No_entry`。
 * @note 覆盖层条目与归档条目走两条不同的取数路径，调用方不必区分。
 */
[[nodiscard]] lib::Result<lib::u64, Fs_err> size_of(lib::u64 entry) noexcept;

/** @brief 条目的修改时间（秒）。覆盖层条目给出记下的那个值；归档条目目前恒 0，
 * 归档条目的 mtime 来自 cpio 头；覆盖层条目来自 `overlay_set_mtime`。
 * 归档是构建期固化的，所以它的 mtime 是一个【固定值】（可复现构建），不是"现在"。 */
[[nodiscard]] lib::u32 mtime_of(lib::u64 entry) noexcept;

/** @brief 归档里是否存在这个名字（不论它是普通文件还是目录）。
 * 与 `open` 的区别：`open` 只认普通文件，而"要不要新建"必须看全部名字。 */
[[nodiscard]] bool archive_has(const char* path) noexcept;

/**
 * @brief 条目的模式字（`st_mode` 的形状：低 12 位是权限，高位是文件类型）。
 * @param[in] entry 条目编号。
 * @return 成功返回模式字；条目不存在返回 `No_entry`。
 * @note 这里给的是原始模式字而不是"是不是目录"：判目录要另外看 `is_dir`，
 *       因为归档里的目录是由名字导出的、并没有对应条目。
 */
[[nodiscard]] lib::Result<lib::u32, Fs_err> mode_of(lib::u64 entry) noexcept;

/** @brief 文件内容的只读视图（归档是零拷贝；覆盖层给出它那段静态缓冲）。
 * `execve` 直接把它交给 `vm::load_elf`，不需要中间缓冲。 */
[[nodiscard]] lib::Result<lib::Span<const lib::u8>, Fs_err> entry_span(lib::u64 entry) noexcept;

/** @brief 从文件偏移 `off` 读最多 `n` 字节进 `dst`；返回实际读到的字节数
 * （到末尾返回 0，不报错 —— 与 POSIX 的 `read` 一致）。 */
[[nodiscard]] lib::Result<lib::usize, Fs_err>
read_at(lib::u64 entry, lib::u64 off, void* dst, lib::usize n) noexcept;

/** @brief 诊断：把第 `i` 个条目的名字写进 `out`（最多 `cap` 字节，总是 NUL 结尾）。 */
[[nodiscard]] bool name_at(lib::usize i, char* out, lib::usize cap) noexcept;

//  ---- B2：目录视图 ----
//
// v1 的归档是扁平的：`/bin/echo` 只是一个"名字里带斜杠"的条目，
// 归档里没有 `/bin` 这一条。所以目录由名字导出 ——
// 不建索引、不分配内存，每次枚举线性扫描（v1 只有几个条目）。
//
// 这是 initramfs 的常规做法（真内核在这里建 dcache）；v1 直接扫。
// 覆盖层里的条目也参与目录视图，于是运行时新建的文件能被 `ls` 看到。

/** @brief `open` 的返回值：这是一个目录，归档里没有对应条目。 */
inline constexpr lib::u64 Dir_marker = 0xFFFF'FFFF'FFFF'FFFFull;

/** @brief 一个目录项（按值返回：不把裸指针放出模块，参见 F10）。 */
struct Dir_item {
    char      name[Cpio_max_name]{};   // F14
    lib::u64  size   = 0;
    bool      is_dir = false;
    bool      valid  = false;
};

/** @brief `path` 是不是一个目录（`/`，或某个条目的前缀目录，或覆盖层条目名给出的目录）。 */
[[nodiscard]] bool is_dir(const char* path) noexcept;

/** @brief 第 `n` 个直接子项（已去重）。`valid == false` 表示没有第 n 个。 */
[[nodiscard]] Dir_item dir_item(const char* dir, lib::u64 n) noexcept;

/** @brief 目录身份解析。根目录恒为 0，已删除目录返回失败。 */
[[nodiscard]] bool dir_id(const char* path, lib::u64& id) noexcept;
[[nodiscard]] bool dir_path(lib::u64 id, char* out, lib::usize cap) noexcept;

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

/** @brief openat 派生基线用到的固定上限（数值与派生基线表一致）：
 *   - `File_read_only`：只持 `Dir::Lookup` 时能派生的 `File` 上限；
 *   - `File_read_write`：再加上 `Dir::Write` 之后的上限（含 `Truncate`）；
 *   - `Dir_lookup_read`：由 `Dir::Lookup` 派生的子目录上限。
 * 新建的对象不受上限约束，拿该类型的全部权利。 */
inline constexpr File_obj::Spec File_read_only{ 0x0F };    // Read|Seek|GetAttr|Execute
inline constexpr File_obj::Spec File_read_write{ 0x3F };   // 上面再加 Write|Truncate
inline constexpr Dir_obj::Spec  Dir_lookup_read{ 0x03 };   // Lookup|Read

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

/** @brief 按绝对路径查覆盖层条目（只查覆盖层，不查归档）。 */
[[nodiscard]] bool overlay_lookup(const char* path, Overlay_info* out) noexcept;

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

/** @brief 新建一个覆盖层条目。已存在同名条目或归档里有同名文件时返回 `No_entry` 之外的
 * 语义要看清：调用方必须先用 `open`/`overlay_lookup` 判断是否已存在。
 * `mode` 只取低 12 位权限。表满返回 `No_space`。 */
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
