#ifndef KERNEL_FS_FS_HPP
#define KERNEL_FS_FS_HPP

/* fs：只读 initramfs（V11）。
 *
 * 格式是 **CPIO newc** —— Linux initramfs 用的那个。选它是因为所有字段都是
 * **8 位十六进制 ASCII**：不用处理字节序，而且它是真实世界在用的格式。
 *
 * 零拷贝：文件内容**不复制**，`read_at` 直接从归档里搬字节。
 * 归档本身在内核镜像里（`.initramfs` 段），由 `arch::initramfs_begin/size` 给出。
 *
 * v1 是**只读**的：没有写、没有创建、没有目录树（路径是扁平的绝对路径）。*/

#include <kernel/cap/space.hpp>
#include <kernel/lib/core_cap.hpp>
#include <kernel/lib/core_result.hpp>
#include <kernel/lib/core_span.hpp>
#include <kernel/lib/types.hpp>

namespace kernel::fs {

/* `File` 对象类型（S3.7.2 的 7 个带权利类型之一）。
 *
 * **C5（"POSIX 是视图"）在这里落地**：用户拿到的 fd **不是**内核里另开的一张表，
 * 而是**一个能力的视图** —— `openat` 铸造一个 `File` 能力，fd 只是它的编号。
 * 于是 `close` = 释放能力、**`SCM_RIGHTS` 传递 = `Transfer` 闸门**（S5.3 原文：
 * "`Transfer`：交给其他主体（对应 `SCM_RIGHTS`）"）。*/
struct File_obj {
    enum class R : lib::u16 { Read = 1, Write = 2 };

    struct Spec {
        lib::u16 mask = 0;   // F14
    };

    static constexpr Spec full() noexcept { return Spec{ 0x3 }; }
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

enum class Fs_err : lib::u8 {
    Bad_magic,       // 不是 "070701"
    Truncated,       // 归档在条目中间就断了
    Name_too_long,   // 名字段长度不合理
    No_entry,        // 路径不存在
    Not_a_file,      // 是目录或其它非普通文件
    Not_mounted,     // 还没 mount
    Bad_offset,      // 读位置越界
};

inline constexpr lib::u64 Cpio_header_size = 110;   // 6 + 13*8
inline constexpr lib::u64 Cpio_max_name    = 256;

/* --- 纯核心（`src/fs/core_cpio.cpp`）--- */

struct Cpio_entry {
    lib::u64 data_offset = 0;    // F14：内容在归档里的偏移
    lib::u64 data_size   = 0;
    lib::u64 next_offset = 0;    // 下一条目的偏移；0 表示这是 TRAILER（结束）
    lib::u64 name_offset = 0;
    lib::u64 name_size   = 0;    // 含结尾 NUL
    lib::u32 mode        = 0;    // 低 16 位是权限；0o100000 是普通文件
};

/* 解析 `off` 处的一个条目。**全程边界检查**（归档是内嵌的，但仍然不信任它的数字）。 */
[[nodiscard]] lib::Result<Cpio_entry, Fs_err>
parse_cpio_entry(lib::Span<const lib::u8> img, lib::u64 off) noexcept;

/* 条目名是否等于 `path`（逐字节比较，条目名末尾的 NUL 不算）。 */
[[nodiscard]] bool cpio_name_eq(lib::Span<const lib::u8> img, Cpio_entry const& e,
                                const char* path) noexcept;

/* 普通文件？（`mode` 的高位是 `0o100000`） */
[[nodiscard]] constexpr bool cpio_is_regular(lib::u32 mode) noexcept
{
    return (mode & 0o170000u) == 0o100000u;
}

/* --- 副作用外壳（`src/fs/fs.cpp`）--- */

void mount(lib::Span<const lib::u8> archive) noexcept;
[[nodiscard]] bool    mounted() noexcept;
[[nodiscard]] lib::usize entry_count() noexcept;

/* 按**绝对路径**打开；返回可用来 `size_of`/`read_at` 的条目偏移。 */
[[nodiscard]] lib::Result<lib::u64, Fs_err> open(const char* path) noexcept;

[[nodiscard]] lib::Result<lib::u64, Fs_err> size_of(lib::u64 entry) noexcept;

/* 文件内容的**只读视图**（零拷贝 —— 归档就在内核镜像里）。
 * `execve` 直接把它交给 `vm::load_elf`，不需要中间缓冲。 */
[[nodiscard]] lib::Result<lib::Span<const lib::u8>, Fs_err> entry_span(lib::u64 entry) noexcept;

/* 从文件偏移 `off` 读最多 `n` 字节进 `dst`；返回实际读到的字节数
 * （到末尾返回 0，不报错 —— 与 POSIX 的 `read` 一致）。 */
[[nodiscard]] lib::Result<lib::usize, Fs_err>
read_at(lib::u64 entry, lib::u64 off, void* dst, lib::usize n) noexcept;

/* 诊断：把第 `i` 个条目的名字写进 `out`（最多 `cap` 字节，总是 NUL 结尾）。 */
[[nodiscard]] bool name_at(lib::usize i, char* out, lib::usize cap) noexcept;

/* ---- B2：目录视图 ----
 *
 * v1 的归档是**扁平**的：`/bin/echo` 只是一个"名字里带斜杠"的条目，
 * 归档里**没有 `/bin` 这一条**。所以目录**由名字导出** ——
 * 不建索引、不分配内存，每次枚举线性扫描（v1 只有几个条目）。
 *
 * 这是 initramfs 的常规做法（真内核在这里建 dcache）；v1 直接扫。 */

/* `open` 的返回值：这是一个**目录**，归档里没有对应条目。 */
inline constexpr lib::u64 Dir_marker = 0xFFFF'FFFF'FFFF'FFFFull;

/* 一个目录项（**按值返回** —— F10：不把裸指针放出模块）。 */
struct Dir_item {
    char      name[Cpio_max_name]{};   // F14
    lib::u64  size   = 0;
    bool      is_dir = false;
    bool      valid  = false;
};

/* `path` 是不是一个目录（`/`，或某个条目的**前缀目录**）。 */
[[nodiscard]] bool is_dir(const char* path) noexcept;

/* 第 `n` 个**直接子项**（已去重）。`valid == false` 表示没有第 n 个。 */
[[nodiscard]] Dir_item dir_item(const char* dir, lib::u64 n) noexcept;

/* 去重后的目录集合：`0` 号恒为 `/`。
 * fd 里存的是**目录号**（`u64`），所以 `File_desc` 不必装路径字符串。 */
[[nodiscard]] bool dir_path(lib::u64 id, char* out, lib::usize cap) noexcept;
[[nodiscard]] lib::u64 dir_total() noexcept;

} // namespace kernel::fs

#endif
