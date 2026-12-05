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
    Read_only,
    Unmounted_volume,
    Device_error,
    Retry,
    Unsupported,
    Invalid_name,
    Sync_unsupported,   // 卷没有可用的持久同步后端
    Not_directory,
    Not_empty,
    Busy,
    Cross_directory,
    Exists,          // 目标名字已经被占用（`mkdirat`/`renameat2` 的失败路径）
};

inline constexpr lib::usize Max_path = 256;

enum class Node_kind : lib::u8 { File, Directory, Other };
struct Node {
    lib::u64 id = 0;
    Node_kind kind = Node_kind::Other;
    bool read_only = false;
};

// 路径是长度小于 Max_path 的绝对路径。身份经 fs 解释，授权由调用方检查。
[[nodiscard]] lib::Result<Node, Fs_err> lookup(const char* path) noexcept;
/** @brief 查找路径所属的父目录，供路径解析验证；根的父目录仍是根。 */
[[nodiscard]] lib::Result<Node, Fs_err> lookup_parent(const char* path) noexcept;
[[nodiscard]] lib::Result<lib::u64, Fs_err>
create(const char* path, Node_kind kind, lib::u32 mode, lib::u32 now) noexcept;
/** @brief 回滚尚未发布句柄的新建文件，由同一次 open 的失败路径调用。 */
void cancel_create(const char* path, lib::u64 id) noexcept;
[[nodiscard]] lib::Result<lib::Unit, Fs_err> remove(const char* path, Node_kind kind) noexcept;
[[nodiscard]] lib::Result<lib::Unit, Fs_err> rename(const char* from, const char* to) noexcept;
[[nodiscard]] lib::Result<lib::usize, Fs_err>
write_at(lib::u64 entry, lib::u64 off, const void* src, lib::usize n) noexcept;
[[nodiscard]] lib::Result<lib::Unit, Fs_err> truncate(lib::u64 entry) noexcept;
[[nodiscard]] lib::Result<lib::Unit, Fs_err> set_mtime(lib::u64 entry, lib::u32 now) noexcept;

/**
 * @brief 同步文件数据及其元数据，或同步目录及其目录项。
 * @pre kind 为 File 或 Directory，调用方已验证对应的 Write 能力。
 * @return 达到卷的持久化提交点才成功。当前归档和 RAM 返回 Sync_unsupported。
 * @note 文件的同步范围包含对象本身。父目录项由目录句柄另行同步。
 */
[[nodiscard]] lib::Result<lib::Unit, Fs_err> sync(lib::u64 id, Node_kind kind) noexcept;

/* --- 副作用外壳（`src/fs/fs.cpp`）--- */

/**
 * @brief 装载一个归档：把整份 initramfs 交给本模块解析。
 * @param[in] archive 归档字节的只读视图（内核镜像里的 `.initramfs` 段）。
 * @post 解析成功时 `mounted()` 为真、条目数可用；解析失败时保持"未装载"。
 * @note 实现先置"未装载"再解析：中途失败时状态必须落在未装载，
 *       而不是留在上一次的旧镜像上。
 */
void mount(lib::Span<const lib::u8> archive) noexcept;
/** @brief 受信引导挂载独占数据设备。成功返回 nullptr，失败返回静态诊断文本。 */
[[nodiscard]] const char* mount_data() noexcept;
[[nodiscard]] bool    mounted() noexcept;          // 是否已有一个解析成功的归档
[[nodiscard]] lib::usize entry_count() noexcept;   // 归档顶层条目数（诊断用）

/** @brief 打开普通文件，返回仅能经 fs 解释的身份。 */
[[nodiscard]] lib::Result<lib::u64, Fs_err> open(const char* path) noexcept;

// 在首次安装 OFD 时保留一份普通文件引用，最后一份 OFD 引用释放时归还。
// 名字解除链接后，身份和内容仍有效，直到该文件的最后一份打开描述回收。
[[nodiscard]] bool hold_file(lib::u64 entry) noexcept;
void drop_file(lib::u64 entry) noexcept;
[[nodiscard]] lib::u64 file_links(lib::u64 entry) noexcept;

/**
 * @brief 条目的大小（字节）。
 * @param[in] entry `open` 或 `lookup` 给出的文件身份。
 * @return 成功返回字节数；条目不存在返回 `No_entry`。
 * @note 覆盖层条目与归档条目走两条不同的取数路径，调用方不必区分。
 */
[[nodiscard]] lib::Result<lib::u64, Fs_err> size_of(lib::u64 entry) noexcept;

/** @brief 条目的修改时间（秒）。覆盖层条目给出记下的那个值；归档条目目前恒 0，
 * 归档条目的 mtime 来自 cpio 头；覆盖层条目来自 `overlay_set_mtime`。
 * 归档是构建期固化的，所以它的 mtime 是一个【固定值】（可复现构建），不是"现在"。 */
[[nodiscard]] lib::u32 mtime_of(lib::u64 entry) noexcept;


/**
 * @brief 条目的模式字（`st_mode` 的形状：低 12 位是权限，高位是文件类型）。
 * @param[in] entry 条目编号。
 * @return 成功返回模式字；条目不存在返回 `No_entry`。
 * @note 归档投影目录没有对应的原始模式字。目录类型由 `lookup` 给出，
 *       目录身份通过 `dir_path` 转回路径。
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

/** @brief 一个目录项（按值返回：不把裸指针放出模块，参见 F10）。 */
struct Dir_item {
    char      name[Max_path]{};   // F14
    lib::u64  size   = 0;
    bool      is_dir = false;
    bool      valid  = false;
};

/** @brief 第 `n` 个直接子项（已去重）。`valid == false` 表示没有第 n 个。 */
[[nodiscard]] Dir_item dir_item(const char* dir, lib::u64 n) noexcept;

/** @brief 目录身份解析。根目录恒为 0，已删除目录返回失败。 */
[[nodiscard]] bool dir_path(lib::u64 id, char* out, lib::usize cap) noexcept;

/** @brief openat 派生基线用到的固定上限（数值与派生基线表一致）：
 *   - `File_read_only`：只持 `Dir::Lookup` 时能派生的 `File` 上限；
 *   - `File_read_write`：再加上 `Dir::Write` 之后的上限（含 `Truncate`）；
 *   - `Dir_lookup_read`：由 `Dir::Lookup` 派生的子目录上限。
 * 新建的对象不受上限约束，拿该类型的全部权利。 */
inline constexpr File_obj::Spec File_read_only{ 0x0F };    // Read|Seek|GetAttr|Execute
inline constexpr File_obj::Spec File_read_write{ 0x3F };   // 上面再加 Write|Truncate
inline constexpr Dir_obj::Spec  Dir_lookup_read{ 0x03 };   // Lookup|Read

} // namespace kernel::fs

#endif
