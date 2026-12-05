/**
 * @brief 持久卷 v1 的对象和盘面接口。
 * @resp 定义快照编解码数据及 fs 内部的存储入口。
 * @nonresp 能力检查由 syscall 负责，设备访问由 dev 提供。
 * @onfail 拒绝无效盘面或返回对应的 Fs_err。
 */
#pragma once

#include <kernel/fs/fs.hpp>

namespace kernel::fs::data {

using lib::u8;
using lib::u32;
using lib::u64;
using lib::usize;
template<class T> using Result = lib::Result<T, Fs_err>;

constexpr usize Sector = 512;
constexpr usize Slot_sectors = 2048;
constexpr usize Max_objects = 32;
constexpr usize Record_size = 256;
constexpr usize Table_size = Max_objects * Record_size;
constexpr usize Max_name = 224;
constexpr usize Max_file = 16 * 1024;
constexpr usize Max_data = (Max_objects - 1) * Max_file;
constexpr u64 Tag = 1ull << 62;
constexpr u64 Root = Tag;

struct Record {
    u64 id = 0;
    u64 parent = 0;
    u32 offset = 0;
    u32 size = 0;
    u32 mtime = 0;
    lib::u16 mode = 0;
    u8 kind = 0;
    u8 length = 0;
    char name[Max_name + 1]{};
};

constexpr u8 File = 1;
constexpr u8 Directory = 2;

struct Object {
    Record record{};
    u32 created = 0;
    u8 bytes[Max_file]{};
};

struct Snapshot {
    Object objects[Max_objects]{};
    u64 generation = 0;
    u64 next_id = 0;
};

struct Image {
    u8 header[Sector]{};
    u8 records[Table_size]{};
    u8 payload[Max_data]{};
};

struct Header {
    u64 generation = 0;
    u64 next_id = 0;
    usize count = 0;
    usize bytes = 0;
};

[[nodiscard]] bool zero_bytes(const u8* bytes, usize count) noexcept;
[[nodiscard]] bool read_header(const Image& img, Header& out) noexcept;
[[nodiscard]] bool decode(const Image& img, const Header& header, Snapshot& out) noexcept;
[[nodiscard]] Header encode(const Snapshot& snapshot, Image& out) noexcept;
[[nodiscard]] bool valid_name(const char* name, usize size) noexcept;

[[nodiscard]] inline bool owns(u64 id) noexcept { return (id >> 62) == 1; }
[[nodiscard]] const char* mount() noexcept;
[[nodiscard]] bool mounted() noexcept;
[[nodiscard]] Result<Node> lookup(const char* path) noexcept;
[[nodiscard]] const Object* object(u64 id) noexcept;
[[nodiscard]] Result<u64> create(const char* path, u64 parent, Node_kind kind, u32 mode, u32 now) noexcept;
[[nodiscard]] Result<lib::Unit> remove(u64 id) noexcept;
[[nodiscard]] Result<lib::Unit> rename(u64 id, u64 parent, const char* path) noexcept;
[[nodiscard]] bool hold_file(u64 id) noexcept;
void drop_file(u64 id) noexcept;
[[nodiscard]] u64 links(u64 id) noexcept;
void cancel_create(u64 id) noexcept;
[[nodiscard]] Result<usize> write(u64 id, u64 offset, const void* src, usize size) noexcept;
[[nodiscard]] Result<lib::Unit> truncate(u64 id) noexcept;
[[nodiscard]] Result<lib::Unit> set_mtime(u64 id, u32 now) noexcept;
[[nodiscard]] Result<lib::Unit> sync(u64 id, Node_kind kind) noexcept;
[[nodiscard]] Dir_item dir_item(const char* path, u64 index) noexcept;
[[nodiscard]] bool dir_path(u64 id, char* out, usize cap) noexcept;

} // namespace kernel::fs::data
