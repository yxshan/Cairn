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
    u64 generations[Max_objects]{};
    u32 refs[Max_objects]{};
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

constexpr u64 Slot_bits = 5;
constexpr u64 Generation_max = (Tag - 1) >> Slot_bits;
static_assert(Max_objects == (1u << Slot_bits));

usize slot_of(u64 handle) noexcept { return handle & (Max_objects - 1); }

u64 handle_of(const Volume& v, usize slot) noexcept
{
    return Tag | (v.generations[slot] << Slot_bits) | slot;
}

Object* mutable_object(u64 handle) noexcept
{
    if (!mounted() || !owns(handle)) { return nullptr; }
    auto& v = volume();
    const auto index = slot_of(handle);
    auto& object = v.work.objects[index];
    if (handle_of(v, index) != handle || object.record.id == 0) { return nullptr; }
    return &object;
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

void unlink_record(Record& r) noexcept
{
    r.parent = 0;
    r.length = 0;
    r.name[0] = 0;
}

struct Name {
    const char* text = nullptr;
    usize length = 0;
};

Result<Name> leaf_name(const char* path) noexcept
{
    const char* last = path;
    const char* end = path;
    for (; *end != 0; ++end) {
        if (*end == '/') { last = end + 1; }
    }
    const auto length = static_cast<usize>(end - last);
    if (length > Max_name) { return lib::unexpected(Fs_err::Name_too_long); }
    if (!valid_name(last, length)) { return lib::unexpected(Fs_err::Invalid_name); }
    return Name{last, length};
}

void link_record(Record& r, u64 parent, Name name) noexcept
{
    r.parent = parent;
    r.length = static_cast<u8>(name.length);
    for (usize i = 0; i < name.length; ++i) { r.name[i] = name.text[i]; }
    r.name[name.length] = 0;
}

void collect_work(Volume& v, usize index) noexcept
{
    auto& r = v.work.objects[index].record;
    if (index != 0 && r.parent == 0 && v.refs[index] == 0) { r.id = 0; }
}

usize free_slot(const Volume& v) noexcept
{
    for (usize i = 1; i < Max_objects; ++i) {
        if (v.work.objects[i].record.id == 0 && v.saved.objects[i].record.id == 0
            && v.generations[i] < Generation_max) { return i; }
    }
    return Max_objects;
}

void commit_file(Volume& v, usize index) noexcept
{
    const auto old_link = v.saved.objects[index].record;
    v.next.objects[index] = v.work.objects[index];
    store_link(v.next.objects[index].record, old_link);
}

bool prune_detached(Volume& v, usize index) noexcept
{
    auto& r = v.next.objects[index].record;
    if (r.id == 0) { return false; }
    if (r.parent != 0 && index_of(v.next, r.parent) == Max_objects) { unlink_record(r); }
    if (r.parent != 0 || v.work.objects[index].record.id != 0) { return false; }
    r = {};
    return true;
}

void prune_snapshot(Volume& v) noexcept
{
    // Revisit descendants of erased directories regardless of slot order.
    for (;;) {
        bool erased = false;
        for (usize i = 1; i < Max_objects; ++i) { erased |= prune_detached(v, i); }
        if (!erased) { return; }
    }
}

bool commit_child(Record& saved, const Object& work, u64 parent) noexcept
{
    if (work.record.id == 0 || work.record.parent != parent) {
        if (saved.parent == parent) { unlink_record(saved); }
        return true;
    }
    if (saved.parent != 0 && saved.parent != parent) { return false; }
    if (saved.id == 0) {
        saved.id = work.record.id;
        saved.kind = work.record.kind;
        saved.mode = work.record.mode;
        saved.mtime = work.created;
        saved.size = 0;
    }
    store_link(saved, work.record);
    return true;
}

bool commit_dir(Volume& v, usize index) noexcept
{
    auto& target = v.next.objects[index].record;
    const auto& source = v.work.objects[index].record;
    target.id = source.id;
    target.kind = Directory;
    target.mtime = source.mtime;
    target.mode = source.mode;
    bool complete = true;
    for (usize i = 1; i < Max_objects; ++i) {
        const auto& work = v.work.objects[i];
        auto& saved = v.next.objects[i].record;
        complete &= commit_child(saved, work, source.id);
    }
    return complete;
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
    return Node{handle_of(volume(), index), kind, false};
}

Result<u64> create(const char* path, u64 parent, Node_kind kind, u32 mode, u32 now) noexcept
{
    auto& v = volume();
    if (v.frozen) { return lib::unexpected(Fs_err::Device_error); }
    const auto name = leaf_name(path);
    if (!name.has_value()) { return lib::unexpected(name.error()); }
    const auto* dir = object(parent);
    if (dir == nullptr || dir->record.kind != Directory) { return lib::unexpected(Fs_err::Not_directory); }
    const auto index = free_slot(v);
    if (index == Max_objects || v.work.next_id == ~u64{0}) { return lib::unexpected(Fs_err::No_space); }
    auto& obj = v.work.objects[index];
    obj.record = {};
    obj.created = now;
    ++v.generations[index];
    obj.record.id = v.work.next_id++;
    obj.record.kind = kind == Node_kind::Directory ? Directory : File;
    obj.record.mode = static_cast<lib::u16>(mode & 0777 & ~0022u);
    obj.record.mtime = now;
    link_record(obj.record, dir->record.id, name.value());
    return handle_of(v, index);
}

void cancel_create(u64 id) noexcept
{
    auto* obj = mutable_object(id);
    if (obj != nullptr) { obj->record = {}; }
}

Status remove(u64 id) noexcept
{
    auto& v = volume();
    if (v.frozen) { return lib::unexpected(Fs_err::Device_error); }
    auto* obj = mutable_object(id);
    if (obj == nullptr) { return lib::unexpected(Fs_err::No_entry); }
    if (id == Root) { return lib::unexpected(Fs_err::Busy); }
    for (const auto& item : v.work.objects) {
        if (item.record.id != 0 && item.record.parent == obj->record.id) {
            return lib::unexpected(Fs_err::Not_empty);
        }
    }
    unlink_record(obj->record);
    collect_work(v, slot_of(id));
    return lib::Unit{};
}

Status rename(u64 id, u64 parent, const char* path) noexcept
{
    if (volume().frozen) { return lib::unexpected(Fs_err::Device_error); }
    const auto name = leaf_name(path);
    if (!name.has_value()) { return lib::unexpected(name.error()); }
    const auto* dir = object(parent);
    auto* target = mutable_object(id);
    if (target == nullptr) { return lib::unexpected(Fs_err::No_entry); }
    if (dir == nullptr || dir->record.kind != Directory) { return lib::unexpected(Fs_err::Not_directory); }
    if (target->record.kind != File) { return lib::unexpected(Fs_err::Is_dir); }
    link_record(target->record, dir->record.id, name.value());
    return lib::Unit{};
}

bool hold_file(u64 id) noexcept
{
    const auto* obj = object(id);
    if (obj == nullptr || obj->record.kind != File) { return false; }
    ++volume().refs[slot_of(id)];
    return true;
}

void drop_file(u64 id) noexcept
{
    if (object(id) == nullptr) { return; }
    auto& v = volume();
    const auto index = slot_of(id);
    if (v.refs[index] == 0) { return; }
    --v.refs[index];
    collect_work(v, index);
}

u64 links(u64 id) noexcept
{
    const auto* obj = object(id);
    return obj != nullptr && obj->record.parent != 0 ? 1 : 0;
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

    const auto index = slot_of(id);
    v.next = v.saved;
    bool complete = true;
    if (desired == File) { commit_file(v, index); }
    else { complete = commit_dir(v, index); }
    prune_snapshot(v);
    v.next.generation = v.saved.generation + 1;
    v.next.next_id = v.work.next_id;
    const auto slot = 1 - v.active;
    if (!write_slot(v, slot)) {
        v.frozen = true;
        return lib::unexpected(Fs_err::Device_error);
    }
    v.saved = v.next;
    v.active = slot;
    if (!complete) { return lib::unexpected(Fs_err::Retry); }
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
