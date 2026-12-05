/**
 * @brief 持久卷的挂载、对象操作和提交。
 * @resp 持有工作视图和已提交视图，依次写入并发布非当前槽。
 * @nonresp 由 syscall 验证能力；设备队列归 dev 所有。
 * @onfail 挂载失败不发布根，提交 I/O 出错后冻结本次挂载的变更。
 * @see ADR-0037
 */
#include "data.hpp"
#include <kernel/dev/blk.hpp>

namespace kernel::fs::data {
namespace {

struct Volume {
    Snapshot work{};
    Snapshot saved{};
    Snapshot next{};
    Image image{};
    usize active = 0;
    bool mounted = false;
    bool frozen = false;
};

Volume& volume() noexcept
{
    static constinit Volume state{};
    return state;
}

static_assert(Sector == dev::Sector_size);
using Status = Result<lib::Unit>;

bool sectors(bool write, u64 lba, u8* bytes, usize length) noexcept
{
    for (usize off = 0; off < length; off += Sector) {
        const auto result = write ? dev::write_sector(lba++, bytes + off)
                                  : dev::read_sector(lba++, bytes + off);
        if (!result.has_value()) { return false; }
    }
    return true;
}

// 分别验证各个非空槽，再选最大代数。挂载期间只读设备。
const char* inspect_slot(Volume& v, usize slot) noexcept
{
    auto& image = v.image;
    const u64 base = slot * Slot_sectors;
    if (!sectors(false, base, image.header, Sector)) { return "header I/O error"; }
    if (zero_bytes(image.header, Sector)) { return nullptr; }
    Header header{};
    if (!read_header(image, header)) { return "unknown format or invalid header"; }
    if (!sectors(false, base + 1, image.records, Table_size)
        || !sectors(false, base + 17, image.payload, header.bytes)) { return "snapshot I/O error"; }
    if (!decode(image, header, v.next)) { return "invalid snapshot"; }
    if (header.generation == v.saved.generation) { return "duplicate generation"; }
    if (header.generation > v.saved.generation) {
        v.saved = v.next;
        v.active = slot;
    }
    return nullptr;
}

usize index_of(const Snapshot& snapshot, u64 disk_id) noexcept
{
    for (usize i = 0; i < Max_objects; ++i) {
        if (snapshot.objects[i].record.id == disk_id) { return i; }
    }
    return Max_objects;
}

bool reachable(const Snapshot& snapshot, u64 id) noexcept
{
    while (id != 0 && id != 1) {
        const auto index = index_of(snapshot, id);
        if (index == Max_objects) { return false; }
        id = snapshot.objects[index].record.parent;
    }
    return id == 1;
}

void discard_unlinked(Volume& v) noexcept
{
    usize used = 0;
    for (const auto& object : v.saved.objects) {
        if (!reachable(v.saved, object.record.id)) { continue; }
        v.work.objects[used++] = object;
    }
    v.work.generation = v.saved.generation;
    v.work.next_id = v.saved.next_id;
    v.saved = v.work;
}

Object* mutable_object(u64 id) noexcept
{
    const auto index = id & ~Tag;
    if (!mounted() || !owns(id) || index >= Max_objects) { return nullptr; }
    auto& object = volume().work.objects[index];
    return object.record.id == 0 ? nullptr : &object;
}

const char* relative(const char* path) noexcept
{
    while (path[0] == '/' && path[1] == '/') { ++path; }
    return path + 5; // fs 已确认首段是 /data
}

usize child(u64 parent, const char* name, usize length) noexcept
{
    const auto& objects = volume().work.objects;
    for (usize i = 1; i < Max_objects; ++i) {
        const auto& r = objects[i].record;
        if (r.id == 0 || r.parent != parent || r.length != length) { continue; }
        usize k = 0;
        while (k < length && r.name[k] == name[k]) { ++k; }
        if (k == length) { return i; }
    }
    return Max_objects;
}

void store_link(Record& target, const Record& source) noexcept
{
    target.parent = source.parent;
    target.length = source.length;
    for (usize i = 0; i <= source.length; ++i) { target.name[i] = source.name[i]; }
}

void commit_file(Volume& v, usize index) noexcept
{
    const auto old_link = v.saved.objects[index].record;
    v.next.objects[index] = v.work.objects[index];
    store_link(v.next.objects[index].record, old_link);
}

void commit_dir(Volume& v, usize index) noexcept
{
    auto& target = v.next.objects[index].record;
    const auto& source = v.work.objects[index].record;
    target.id = source.id;
    target.kind = Directory;
    target.mtime = source.mtime;
    target.mode = source.mode;
    for (usize i = 1; i < Max_objects; ++i) {
        const auto& work = v.work.objects[i];
        if (work.record.id == 0 || work.record.parent != source.id) { continue; }
        auto& saved = v.next.objects[i].record;
        if (saved.id == 0) {
            saved.id = work.record.id;
            saved.kind = work.record.kind;
            saved.mode = work.record.mode;
            saved.mtime = work.created;
            saved.size = 0;
        }
        store_link(saved, work.record);
    }
}

bool write_slot(Volume& v, usize slot) noexcept
{
    const auto h = encode(v.next, v.image);
    const u64 base = slot * Slot_sectors;
    const u8 empty[Sector]{};
    if (!dev::write_sector(base, empty).has_value() || !dev::flush().has_value()) { return false; }
    if (!sectors(true, base + 1, v.image.records, Table_size)
        || !sectors(true, base + 17, v.image.payload, h.bytes)
        || !dev::flush().has_value()) { return false; }
    return dev::write_sector(base, v.image.header).has_value() && dev::flush().has_value();
}

} // namespace

const char* mount() noexcept
{
    auto& v = volume();
    if (v.mounted) { return nullptr; }
    if (!dev::present() || dev::capacity_sectors() != Slot_sectors * 2) {
        return "missing device or wrong capacity";
    }
    if (!dev::flush_supported()) { return "flush unsupported"; }
    v.saved.generation = 0;
    for (usize slot = 0; slot < 2; ++slot) {
        if (const char* err = inspect_slot(v, slot); err != nullptr) { return err; }
    }
    if (v.saved.generation == 0) { return "no committed snapshot"; }
    discard_unlinked(v);
    v.mounted = true;
    return nullptr;
}

bool mounted() noexcept { return volume().mounted; }

const Object* object(u64 id) noexcept { return mutable_object(id); }

Result<Node> lookup(const char* path) noexcept
{
    if (!mounted()) { return lib::unexpected(Fs_err::Unmounted_volume); }
    const auto& objects = volume().work.objects;
    usize index = 0;
    const char* cursor = relative(path);
    while (*cursor != 0) {
        while (*cursor == '/') { ++cursor; }
        if (*cursor == 0) { break; }
        if (objects[index].record.kind != Directory) { return lib::unexpected(Fs_err::Not_directory); }
        usize n = 0;
        while (cursor[n] != 0 && cursor[n] != '/') { ++n; }
        index = child(objects[index].record.id, cursor, n);
        if (index == Max_objects) { return lib::unexpected(Fs_err::No_entry); }
        cursor += n;
    }
    const auto kind = objects[index].record.kind == File ? Node_kind::File : Node_kind::Directory;
    return Node{Tag | index, kind, false};
}

Result<u64> create(const char* path, u32 mode, u32 now) noexcept
{
    auto& v = volume();
    if (v.frozen) { return lib::unexpected(Fs_err::Device_error); }
    const char* name = relative(path);
    while (*name == '/') { ++name; }
    usize length = 0;
    while (name[length] != 0 && name[length] != '/') { ++length; }
    if (name[length] != 0) { return lib::unexpected(Fs_err::Unsupported); }
    if (length > Max_name) { return lib::unexpected(Fs_err::Name_too_long); }
    if (!valid_name(name, length)) { return lib::unexpected(Fs_err::Invalid_name); }
    const auto index = index_of(v.work, 0);
    if (index == Max_objects || v.work.next_id == ~u64{0}) { return lib::unexpected(Fs_err::No_space); }
    auto& obj = v.work.objects[index];
    obj.record = {};
    obj.created = now;
    obj.record.id = v.work.next_id++;
    obj.record.parent = 1;
    obj.record.kind = File;
    obj.record.mode = static_cast<lib::u16>(mode & 0777 & ~0022u);
    obj.record.mtime = now;
    obj.record.length = static_cast<u8>(length);
    for (usize i = 0; i < length; ++i) { obj.record.name[i] = name[i]; }
    return Tag | index;
}

void cancel_create(u64 id) noexcept
{
    auto* obj = mutable_object(id);
    if (obj != nullptr) { obj->record.id = 0; }
}

Result<usize> write(u64 id, u64 off, const void* src, usize size) noexcept
{
    if (volume().frozen) { return lib::unexpected(Fs_err::Device_error); }
    auto* obj = mutable_object(id);
    if (obj == nullptr) { return lib::unexpected(Fs_err::No_entry); }
    if (obj->record.kind != File) { return lib::unexpected(Fs_err::Is_dir); }
    if (size == 0) { return usize{0}; }
    if (off > Max_file || size > Max_file - off) { return lib::unexpected(Fs_err::Too_big); }
    for (usize i = obj->record.size; i < off; ++i) { obj->bytes[i] = 0; }
    const auto* from = static_cast<const u8*>(src);
    for (usize i = 0; i < size; ++i) { obj->bytes[off + i] = from[i]; }
    if (off + size > obj->record.size) { obj->record.size = static_cast<u32>(off + size); }
    return size;
}

Status truncate(u64 id) noexcept
{
    if (volume().frozen) { return lib::unexpected(Fs_err::Device_error); }
    auto* obj = mutable_object(id);
    if (obj == nullptr) { return lib::unexpected(Fs_err::No_entry); }
    if (obj->record.kind != File) { return lib::unexpected(Fs_err::Is_dir); }
    obj->record.size = 0;
    return lib::Unit{};
}

Status set_mtime(u64 id, u32 now) noexcept
{
    if (volume().frozen) { return lib::unexpected(Fs_err::Device_error); }
    auto* obj = mutable_object(id);
    if (obj == nullptr) { return lib::unexpected(Fs_err::No_entry); }
    obj->record.mtime = now;
    return lib::Unit{};
}

Status sync(u64 id, Node_kind kind) noexcept
{
    auto& v = volume();
    const auto* entry = object(id);
    const auto desired = kind == Node_kind::Directory ? Directory : File;
    if (entry == nullptr || entry->record.kind != desired) { return lib::unexpected(Fs_err::No_entry); }
    if (v.frozen) { return lib::unexpected(Fs_err::Device_error); }
    if (v.saved.generation == ~u64{0}) { return lib::unexpected(Fs_err::No_space); }

    v.next = v.saved;
    if (desired == File) { commit_file(v, id & ~Tag); }
    else { commit_dir(v, id & ~Tag); }
    v.next.generation = v.saved.generation + 1;
    v.next.next_id = v.work.next_id;
    const auto slot = 1 - v.active;
    if (!write_slot(v, slot)) {
        v.frozen = true;
        return lib::unexpected(Fs_err::Device_error);
    }
    v.saved = v.next;
    v.active = slot;
    return lib::Unit{};
}

Dir_item dir_item(const char* path, u64 index) noexcept
{
    const auto node = lookup(path);
    if (!node.has_value() || node.value().kind != Node_kind::Directory) { return {}; }
    const auto id = object(node.value().id)->record.id;
    for (const auto& child : volume().work.objects) {
        const auto& r = child.record;
        if (r.id == 0 || r.parent != id) { continue; }
        if (index != 0) { --index; continue; }
        Dir_item item{};
        for (usize i = 0; i < r.length; ++i) { item.name[i] = r.name[i]; }
        item.size = r.size;
        item.is_dir = r.kind == Directory;
        item.valid = true;
        return item;
    }
    return {};
}

bool dir_path(u64 id, char* out, usize cap) noexcept
{
    const auto* obj = object(id);
    if (obj == nullptr || obj->record.kind != Directory) { return false; }
    char path[Max_path]{};
    usize start = Max_path - 1;
    while (obj->record.id != 1) {
        const auto& r = obj->record;
        if (start <= r.length) { return false; }
        start -= r.length;
        for (usize i = 0; i < r.length; ++i) { path[start + i] = r.name[i]; }
        path[--start] = '/';
        const auto index = index_of(volume().work, r.parent);
        if (index == Max_objects) { return false; }
        obj = &volume().work.objects[index];
    }
    constexpr char prefix[] = "/data";
    const auto suffix = Max_path - start;
    if (sizeof(prefix) - 1 + suffix > cap) { return false; }
    for (usize i = 0; i < sizeof(prefix) - 1; ++i) { out[i] = prefix[i]; }
    for (usize i = 0; i < suffix; ++i) { out[sizeof(prefix) - 1 + i] = path[start + i]; }
    return true;
}

} // namespace kernel::fs::data

namespace kernel::fs {
const char* mount_data() noexcept { return data::mount(); }
}
