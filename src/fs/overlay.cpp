#include <kernel/fs/fs.hpp>

/**
 * @brief overlay：initramfs 之上的可写覆盖层。
 *
 * 形状有意做得极窄：32 个固定槽位，每个槽位自带 16 KiB 数据区，数据取自本文件里的
 * 静态池。这样做的两个理由：
 *   1. 不从页分配器取帧，于是"写失败"永远只有容量与权利两种原因，不会中途因为
 *      缺帧而留下一个写了一半的文件（失败路径不得改变状态）；
 *   2. 归档与覆盖层的数据来源在类型上就分开，读路径不必判断"这段内存是谁的"。
 *
 * 覆盖层只服务一种形状：在某个目录里新写一个普通文件。没有子目录、没有符号链接、
 * 没有属主与时间戳的持久化。它是内存态，重启即消失。
 *
 * @resp 覆盖层槽位的生命周期、名字匹配、字节读写与容量上限。
 * @nonresp 判断调用者是否有权写某个目录，那是 syscall 层与能力层的事；本模块
 *          被调到时已经假定授权检查通过了。
 * @onfail 返回 `Fs_err`：容量不足是 `No_space`，超上限是 `Too_big`，
 *          条目号无效是 `No_entry`。任何失败都不改变已有条目的字节与大小。
 * @see docs/adr/0014-Dir的派生基线.md
 */

namespace kernel::fs {

namespace {

using lib::u64;

/* 一个槽位。`name` 存绝对路径（与归档条目名同一形式，例如 "/f1"）。 */
struct Slot {
    bool     used  = false;              // F14
    bool     is_dir = false;             // 显式建过的目录（`mkdirat` 造的）
    char     name[Cpio_max_name] = {};
    lib::u64 size  = 0;
    lib::u32 mode  = 0;
    lib::u32 mtime = 0;
    lib::u32 generation = 0;
    lib::u32 open_count = 0;

    [[nodiscard]] bool linked() const noexcept { return used && name[0] != 0; }
};

constexpr lib::u32 Last_generation = 0x7FFF'FFFFu;

constinit Slot g_slots[Max_overlay]{};
constinit lib::u8 g_data[Max_overlay * Overlay_max_size]{};

/* 长度（不含结尾 NUL）。 */
[[nodiscard]] lib::usize str_len(const char* s) noexcept
{
    lib::usize n = 0;
    while (s[n] != 0) { ++n; }
    return n;
}

/* 去掉结尾斜杠后的长度（根除外），与归档条目名的比较口径一致。 */
[[nodiscard]] lib::usize norm_len(const char* path) noexcept
{
    lib::usize n = str_len(path);
    while (n > 1 && path[n - 1] == '/') { --n; }
    return n;
}

/* 两个名字在"去掉结尾斜杠"的口径下相等。 */
[[nodiscard]] bool name_eq(const char* a, const char* b) noexcept
{
    const lib::usize na = norm_len(a);
    const lib::usize nb = norm_len(b);
    if (na != nb) { return false; }
    for (lib::usize i = 0; i < na; ++i) { if (a[i] != b[i]) { return false; } }
    return true;
}

[[nodiscard]] bool index_ok(lib::u64 idx) noexcept { return idx < Max_overlay; }

[[nodiscard]] lib::u8* data_of(lib::u64 idx) noexcept
{
    return g_data + static_cast<lib::usize>(idx * Overlay_max_size);
}

/* 找槽位下标；`path` 为 0 时表示"第一个未使用的槽位"。 */
[[nodiscard]] lib::u64 find_index(const char* path) noexcept
{
    for (lib::u64 i = 0; i < Max_overlay; ++i) {
        if (path == nullptr) {
            if (!g_slots[i].used && g_slots[i].generation != Last_generation) { return i; }
        } else if (g_slots[i].linked() && name_eq(g_slots[i].name, path)) {
            return i;
        }
    }
    return Max_overlay;      // 无效下标
}

[[nodiscard]] lib::u64 index_of_entry(lib::u64 entry) noexcept
{
    const lib::u64 idx = entry & 0xFFFF'FFFFull;
    if (!overlay_is(entry) || !index_ok(idx) || !g_slots[idx].used) { return Max_overlay; }
    const auto generation = static_cast<lib::u32>((entry & ~Overlay_tag) >> 32);
    return generation == g_slots[idx].generation ? idx : Max_overlay;
}

lib::u64 entry_of_index(lib::u64 idx) noexcept
{
    return Overlay_tag | (static_cast<lib::u64>(g_slots[idx].generation) << 32) | idx;
}

void unlink_slot(Slot& slot) noexcept
{
    slot.name[0] = 0;
    if (slot.open_count == 0) { slot.used = false; }
}

} // namespace

bool overlay_is(lib::u64 entry) noexcept { return (entry & Overlay_tag) != 0; }

bool overlay_hold_file(lib::u64 entry) noexcept
{
    const auto idx = index_of_entry(entry);
    if (!index_ok(idx) || g_slots[idx].is_dir) { return false; }
    ++g_slots[idx].open_count;
    return true;
}

void overlay_drop_file(lib::u64 entry) noexcept
{
    const auto idx = index_of_entry(entry);
    if (!index_ok(idx) || g_slots[idx].open_count == 0) { return; }
    auto& slot = g_slots[idx];
    --slot.open_count;
    if (!slot.linked() && slot.open_count == 0) { slot.used = false; }
}

bool overlay_linked(lib::u64 entry) noexcept
{
    const auto idx = index_of_entry(entry);
    return index_ok(idx) && g_slots[idx].linked();
}

bool overlay_lookup(const char* path, Overlay_info* out) noexcept
{
    if (path == nullptr) { return false; }
    const lib::u64 idx = find_index(path);
    if (!index_ok(idx)) { return false; }
    if (out != nullptr) {
        out->used   = true;
        out->is_dir = g_slots[idx].is_dir;
        out->size  = g_slots[idx].size;
        out->mode  = g_slots[idx].mode;
        out->mtime = g_slots[idx].mtime;
    }
    return true;
}

lib::Result<lib::u64, Fs_err> overlay_open(const char* path) noexcept
{
    if (path == nullptr) { return lib::Result<lib::u64, Fs_err>{ lib::unexpected(Fs_err::No_entry) }; }
    const lib::u64 idx = find_index(path);
    if (!index_ok(idx)) { return lib::Result<lib::u64, Fs_err>{ lib::unexpected(Fs_err::No_entry) }; }
    return lib::Result<lib::u64, Fs_err>{ entry_of_index(idx) };
}

lib::Span<const lib::u8> overlay_span(lib::u64 entry) noexcept
{
    const lib::u64 idx = index_of_entry(entry);
    if (!index_ok(idx) || !g_slots[idx].used) {
        return lib::Span<const lib::u8>{};
    }
    return lib::Span<const lib::u8>{ data_of(idx), static_cast<lib::usize>(g_slots[idx].size) };
}

bool overlay_info(lib::u64 entry, Overlay_info* out) noexcept
{
    if (!overlay_is(entry)) { return false; }
    const lib::u64 idx = index_of_entry(entry);
    if (!index_ok(idx) || !g_slots[idx].used) { return false; }
    if (out != nullptr) {
        out->used   = true;
        out->is_dir = g_slots[idx].is_dir;
        out->size  = g_slots[idx].size;
        out->mode  = g_slots[idx].mode;
        out->mtime = g_slots[idx].mtime;
    }
    return true;
}

bool overlay_is_dir(const char* path) noexcept
{
    if (path == nullptr) { return false; }
    const lib::u64 idx = find_index(path);
    return index_ok(idx) && g_slots[idx].is_dir;
}

lib::Result<lib::u64, Fs_err> overlay_create(const char* path, lib::u32 mode, lib::u32 now) noexcept
{
    if (path == nullptr) { return lib::Result<lib::u64, Fs_err>{ lib::unexpected(Fs_err::Name_too_long) }; }
    const lib::usize n = norm_len(path);
    if (n == 0 || n >= Cpio_max_name) {
        return lib::Result<lib::u64, Fs_err>{ lib::unexpected(Fs_err::Name_too_long) };
    }
    //  已经存在就不算创建：调用方必须先判断，这里只做一次防御性复核，
    // 因为重复创建会静默丢掉上一个文件的内容。
    if (index_ok(find_index(path))) {
        return lib::Result<lib::u64, Fs_err>{ lib::unexpected(Fs_err::Is_dir) };
    }
    const lib::u64 idx = find_index(nullptr);
    if (!index_ok(idx)) {
        return lib::Result<lib::u64, Fs_err>{ lib::unexpected(Fs_err::No_space) };
    }

    Slot& s = g_slots[idx];
    ++s.generation;
    s.used = true;
    s.is_dir = false;
    for (lib::usize i = 0; i < n; ++i) { s.name[i] = path[i]; }
    s.name[n] = 0;
    s.size  = 0;
    //  权限位按固定的掩码削减（本内核没有用户可设的 `umask`），
    // 类型位固定为普通文件。
    s.mode  = Overlay_file_mode | (mode & 0o777 & ~Fixed_umask);
    s.mtime = now;

    return lib::Result<lib::u64, Fs_err>{ entry_of_index(idx) };
}

lib::Result<lib::u64, Fs_err> overlay_mkdir(const char* path, lib::u32 mode, lib::u32 now) noexcept
{
    if (path == nullptr) { return lib::Result<lib::u64, Fs_err>{ lib::unexpected(Fs_err::Name_too_long) }; }
    const lib::usize n = norm_len(path);
    if (n == 0 || n >= Cpio_max_name) {
        return lib::Result<lib::u64, Fs_err>{ lib::unexpected(Fs_err::Name_too_long) };
    }
    /* 名字已被占用（文件或目录） 明确的 `Exists`，交给调用点翻译成 `-EEXIST`。 */
    if (index_ok(find_index(path))) {
        return lib::Result<lib::u64, Fs_err>{ lib::unexpected(Fs_err::Exists) };
    }
    const lib::u64 idx = find_index(nullptr);
    if (!index_ok(idx)) {
        return lib::Result<lib::u64, Fs_err>{ lib::unexpected(Fs_err::No_space) };
    }

    Slot& s = g_slots[idx];
    ++s.generation;
    s.used = true;
    s.is_dir = true;
    for (lib::usize i = 0; i < n; ++i) { s.name[i] = path[i]; }
    s.name[n] = 0;
    s.size  = 0;
    s.mode  = 0o040000u | (mode & 0o777 & ~Fixed_umask);
    s.mtime = now;
    return lib::Result<lib::u64, Fs_err>{ entry_of_index(idx) };
}

lib::Result<lib::Unit, Fs_err> overlay_unlink(const char* path) noexcept
{
    if (path == nullptr) { return lib::Result<lib::Unit, Fs_err>{ lib::unexpected(Fs_err::No_entry) }; }
    const lib::u64 idx = find_index(path);
    if (!index_ok(idx)) {
        return lib::Result<lib::Unit, Fs_err>{ lib::unexpected(Fs_err::No_entry) };
    }
    //  目录还留着子项就不删：留着的话那些子项会变成"父目录不存在"的孤儿，
    // 而 `is_dir` 是从名字导出的，它们会看起来仍然可打开。
    if (g_slots[idx].is_dir) {
        char child[Cpio_max_name]{};
        const lib::usize plen = norm_len(path);
        for (lib::u64 k = 0; k < Max_overlay; ++k) {
            if (!g_slots[k].linked() || k == idx) { continue; }
            const lib::usize clen = norm_len(g_slots[k].name);
            if (clen <= plen + 1) { continue; }
            bool same = true;
            for (lib::usize i = 0; i < plen && same; ++i) {
                if (g_slots[k].name[i] != path[i]) { same = false; }
            }
            if (same && g_slots[k].name[plen] == '/') { child[0] = 1; break; }
        }
        if (child[0] != 0) {
            return lib::Result<lib::Unit, Fs_err>{ lib::unexpected(Fs_err::No_space) };
        }
    }
    unlink_slot(g_slots[idx]);
    return lib::Result<lib::Unit, Fs_err>{ lib::Unit{} };
}

lib::Result<lib::Unit, Fs_err> overlay_rename(const char* from, const char* to) noexcept
{
    if (from == nullptr || to == nullptr) {
        return lib::Result<lib::Unit, Fs_err>{ lib::unexpected(Fs_err::No_entry) };
    }
    const lib::u64 src = find_index(from);
    if (!index_ok(src)) {
        return lib::Result<lib::Unit, Fs_err>{ lib::unexpected(Fs_err::No_entry) };
    }
    /* 目录不搬名字：子项存的是绝对路径，改父目录名会让它们全部失配。 */
    if (g_slots[src].is_dir) {
        return lib::Result<lib::Unit, Fs_err>{ lib::unexpected(Fs_err::Is_dir) };
    }
    if (index_ok(find_index(to))) {
        return lib::Result<lib::Unit, Fs_err>{ lib::unexpected(Fs_err::Exists) };
    }
    const lib::usize n = norm_len(to);
    if (n == 0 || n >= Cpio_max_name) {
        return lib::Result<lib::Unit, Fs_err>{ lib::unexpected(Fs_err::Name_too_long) };
    }
    for (lib::usize i = 0; i < n; ++i) { g_slots[src].name[i] = to[i]; }
    g_slots[src].name[n] = 0;
    return lib::Result<lib::Unit, Fs_err>{ lib::Unit{} };
}

bool overlay_dir_path(lib::u64 entry, char* out, lib::usize cap) noexcept
{
    if (out == nullptr || cap == 0) { return false; }
    const auto idx = index_of_entry(entry);
    if (!index_ok(idx) || !g_slots[idx].is_dir || !g_slots[idx].linked()) { return false; }
    const auto& name = g_slots[idx].name;
    lib::usize w = 0;
    for (; w + 1 < cap && name[w] != 0; ++w) { out[w] = name[w]; }
    out[w] = 0;
    return true;
}

lib::Result<lib::usize, Fs_err>
overlay_write(lib::u64 entry, lib::u64 off, const void* src, lib::usize n) noexcept
{
    if (!overlay_is(entry)) { return lib::Result<lib::usize, Fs_err>{ lib::unexpected(Fs_err::No_entry) }; }
    const lib::u64 idx = index_of_entry(entry);
    if (!index_ok(idx) || !g_slots[idx].used) {
        return lib::Result<lib::usize, Fs_err>{ lib::unexpected(Fs_err::No_entry) };
    }
    Slot& s = g_slots[idx];

    /* 容量检查放在任何写入之前：一次写不进去就一个字节都不动。 */
    if (off > Overlay_max_size || n > Overlay_max_size || off + n > Overlay_max_size) {
        return lib::Result<lib::usize, Fs_err>{ lib::unexpected(Fs_err::Too_big) };
    }

    lib::u8* const base = data_of(idx);
    //  空洞填 0：`lseek` 之后写入、或者 `O_APPEND` 语义之外的非连续写，
    // 读回来必须是 0 而不是上一次留下的残值。
    for (lib::u64 k = s.size; k < off; ++k) { base[k] = 0; }

    const auto* const p = static_cast<const lib::u8*>(src);
    for (lib::usize k = 0; k < n; ++k) { base[off + k] = p[k]; }

    if (off + n > s.size) { s.size = off + n; }
    return lib::Result<lib::usize, Fs_err>{ n };
}

lib::Result<lib::usize, Fs_err>
overlay_read_at(lib::u64 entry, lib::u64 off, void* dst, lib::usize n) noexcept
{
    if (!overlay_is(entry)) { return lib::Result<lib::usize, Fs_err>{ lib::unexpected(Fs_err::No_entry) }; }
    const lib::u64 idx = index_of_entry(entry);
    if (!index_ok(idx) || !g_slots[idx].used) {
        return lib::Result<lib::usize, Fs_err>{ lib::unexpected(Fs_err::No_entry) };
    }
    const Slot& s = g_slots[idx];
    if (off >= s.size) { return lib::Result<lib::usize, Fs_err>{ static_cast<lib::usize>(0) }; }

    lib::u64 want = n;
    if (off + want > s.size) { want = s.size - off; }

    const lib::u8* const base = data_of(idx);
    auto* const d = static_cast<lib::u8*>(dst);
    for (lib::u64 k = 0; k < want; ++k) { d[k] = base[off + k]; }
    return lib::Result<lib::usize, Fs_err>{ static_cast<lib::usize>(want) };
}

lib::Result<lib::Unit, Fs_err> overlay_set_mtime(lib::u64 entry, lib::u32 now) noexcept
{
    if (!overlay_is(entry)) { return lib::Result<lib::Unit, Fs_err>{ lib::unexpected(Fs_err::No_entry) }; }
    const lib::u64 idx = index_of_entry(entry);
    if (!index_ok(idx) || !g_slots[idx].used) {
        return lib::Result<lib::Unit, Fs_err>{ lib::unexpected(Fs_err::No_entry) };
    }
    g_slots[idx].mtime = now;
    return lib::Result<lib::Unit, Fs_err>{ lib::Unit{} };
}

lib::Result<lib::Unit, Fs_err> overlay_truncate(lib::u64 entry) noexcept
{
    return overlay_set_size(entry, 0);
}

lib::Result<lib::Unit, Fs_err> overlay_set_size(lib::u64 entry, lib::u64 size) noexcept
{
    if (!overlay_is(entry)) { return lib::Result<lib::Unit, Fs_err>{ lib::unexpected(Fs_err::No_entry) }; }
    const lib::u64 idx = index_of_entry(entry);
    if (!index_ok(idx) || !g_slots[idx].used) {
        return lib::Result<lib::Unit, Fs_err>{ lib::unexpected(Fs_err::No_entry) };
    }
    if (size > Overlay_max_size) {
        return lib::Result<lib::Unit, Fs_err>{ lib::unexpected(Fs_err::Too_big) };
    }
    Slot& s = g_slots[idx];
    lib::u8* const base = data_of(idx);
    for (lib::u64 k = s.size; k < size; ++k) { base[k] = 0; }
    s.size = size;
    return lib::Result<lib::Unit, Fs_err>{ lib::Unit{} };
}

void overlay_reset() noexcept
{
    for (auto& slot : g_slots) { unlink_slot(slot); }
}

lib::u64 overlay_total() noexcept
{
    lib::u64 n = 0;
    for (const auto& slot : g_slots) { if (slot.linked()) { ++n; } }
    return n;
}

bool overlay_name_at(lib::u64 n, char* out, lib::usize cap) noexcept
{
    if (out == nullptr || cap == 0) { return false; }
    lib::u64 seen = 0;
    for (lib::u64 i = 0; i < Max_overlay; ++i) {
        if (!g_slots[i].linked()) { continue; }
        if (seen == n) {
            lib::usize w = 0;
            for (; g_slots[i].name[w] != 0 && w + 1 < cap; ++w) { out[w] = g_slots[i].name[w]; }
            out[w] = 0;
            return true;
        }
        ++seen;
    }
    return false;
}

} // namespace kernel::fs
