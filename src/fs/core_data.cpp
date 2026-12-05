/**
 * @brief 持久卷 v1 的字节编解码和结构校验。
 * @resp 验证大小、校验和、名字和父链，拒绝不符合盘面约束的快照。
 * @nonresp 不访问设备或运行时文件表。
 * @onfail 盘面无效返回 false，调用方丢弃暂存快照。
 * @see ADR-0037
 */
#include "data.hpp"

namespace kernel::fs::data {
namespace {

constexpr char Magic[] = "CAIRNFS1";

template<class T>
constexpr T get(const u8* p) noexcept
{
    T value = 0;
    for (usize i = 0; i < sizeof(T); ++i) { value |= static_cast<T>(static_cast<T>(p[i]) << (8 * i)); }
    return value;
}

template<class T>
void put(u8* p, T value) noexcept
{
    for (usize i = 0; i < sizeof(T); ++i) { p[i] = static_cast<u8>(value >> (8 * i)); }
}

constexpr u32 crc_byte(u32 crc, u8 value) noexcept
{
    crc ^= value;
    for (unsigned i = 0; i < 8; ++i) {
        crc = (crc >> 1) ^ ((crc & 1u) ? 0xedb88320u : 0u);
    }
    return crc;
}

constexpr u32 crc_bytes(u32 crc, const u8* p, usize len) noexcept
{
    for (usize i = 0; i < len; ++i) { crc = crc_byte(crc, p[i]); }
    return crc;
}

constexpr u8 Check[]{'1','2','3','4','5','6','7','8','9'};
static_assert(~crc_bytes(0xffffffffu, Check, sizeof(Check)) == 0xcbf43926u);
static_assert(Table_size == 16 * Sector && Max_data % Sector == 0);
static_assert(Sector + Table_size + Max_data <= Slot_sectors * Sector);

u32 checksum(const Image& img, usize len) noexcept
{
    u32 crc = 0xffffffffu;
    for (usize i = 0; i < Sector; ++i) {
        crc = crc_byte(crc, i >= 40 && i < 44 ? 0 : img.header[i]);
    }
    crc = crc_bytes(crc, img.records, Table_size);
    return ~crc_bytes(crc, img.payload, len);
}

void decode_record(const u8* p, Record& r) noexcept
{
    r.id = get<u64>(p);
    r.parent = get<u64>(p + 8);
    r.offset = get<u32>(p + 16);
    r.size = get<u32>(p + 20);
    r.mtime = get<u32>(p + 24);
    r.mode = get<lib::u16>(p + 28);
    r.kind = p[30];
    r.length = p[31];
    for (usize i = 0; i < Max_name; ++i) { r.name[i] = static_cast<char>(p[32 + i]); }
    r.name[Max_name] = 0;
}

bool valid_record(const Record& r, const u8* p, const Header& h, usize packed) noexcept
{
    if (r.id == 0 || r.id >= h.next_id || r.mode > 0777 || r.length > Max_name) { return false; }
    if (r.kind != File && r.kind != Directory) { return false; }
    if (r.id == 1 && (r.parent != 0 || r.kind != Directory)) { return false; }
    if ((r.parent == 0) != (r.length == 0)) { return false; }
    if (r.length != 0 && !valid_name(r.name, r.length)) { return false; }
    if (!zero_bytes(p + 32 + r.length, Max_name - r.length)) { return false; }
    if (r.kind == Directory) { return r.offset == 0 && r.size == 0; }
    return r.size <= Max_file && r.offset == packed && r.size <= h.bytes - packed;
}

const Record* find(const Snapshot& snapshot, u64 id, usize count) noexcept
{
    for (usize i = 0; i < count; ++i) {
        if (snapshot.objects[i].record.id == id) { return &snapshot.objects[i].record; }
    }
    return nullptr;
}

bool valid_chain(const Snapshot& snap, const Record& record, usize count) noexcept
{
    const Record* at = &record;
    usize length = 5;
    for (usize steps = 0; steps < count; ++steps) {
        if (at->id == 1) { return length < Max_path; }
        if (at->parent == 0) { return true; }
        length += 1 + at->length;
        at = find(snap, at->parent, count);
        if (at == nullptr || at->kind != Directory) { return false; }
    }
    return false;
}

bool same_name(const Record& a, const Record& b) noexcept
{
    if (a.parent == 0 || a.parent != b.parent || a.length != b.length) { return false; }
    for (usize i = 0; i < a.length; ++i) {
        if (a.name[i] != b.name[i]) { return false; }
    }
    return true;
}

bool unique_link(const Snapshot& snap, usize index) noexcept
{
    const auto& candidate = snap.objects[index].record;
    for (usize i = 0; i < index; ++i) {
        if (same_name(candidate, snap.objects[i].record)) { return false; }
    }
    return true;
}

bool valid_tree(const Snapshot& snap, usize count) noexcept
{
    if (snap.objects[0].record.id != 1) { return false; }
    for (usize i = 0; i < count; ++i) {
        const auto& r = snap.objects[i].record;
        if (!valid_chain(snap, r, count) || !unique_link(snap, i)) { return false; }
    }
    return true;
}

void encode_record(u8* p, const Record& r, usize packed) noexcept
{
    put(p, r.id);
    put(p + 8, r.parent);
    put(p + 16, static_cast<u32>(r.kind == File ? packed : 0));
    put(p + 20, r.size);
    put(p + 24, r.mtime);
    put(p + 28, r.mode);
    p[30] = r.kind;
    p[31] = r.length;
    for (usize i = 0; i < r.length; ++i) { p[32 + i] = static_cast<u8>(r.name[i]); }
}

} // namespace

bool zero_bytes(const u8* p, usize count) noexcept
{
    for (usize i = 0; i < count; ++i) {
        if (p[i] != 0) { return false; }
    }
    return true;
}

bool valid_name(const char* name, usize size) noexcept
{
    if (size == 0 || size > Max_name) { return false; }
    if (name[0] == '.' && (size == 1 || (size == 2 && name[1] == '.'))) { return false; }
    for (usize i = 0; i < size; ++i) {
        if (name[i] == 0 || name[i] == '/') { return false; }
    }
    return true;
}

bool read_header(const Image& img, Header& out) noexcept
{
    const auto* p = img.header;
    for (usize i = 0; i < 8; ++i) {
        if (p[i] != static_cast<u8>(Magic[i])) { return false; }
    }
    if (get<u32>(p + 8) != 1 || get<u32>(p + 12) != 2 * Slot_sectors) { return false; }
    if (!zero_bytes(p + 44, Sector - 44)) { return false; }
    out = Header{get<u64>(p + 16), get<u64>(p + 24), get<u32>(p + 32), get<u32>(p + 36)};
    return out.generation != 0 && out.next_id >= 2
        && out.count >= 1 && out.count <= Max_objects && out.bytes <= Max_data;
}

bool decode(const Image& img, const Header& h, Snapshot& out) noexcept
{
    const usize aligned = (h.bytes + Sector - 1) / Sector * Sector;
    if (!zero_bytes(img.payload + h.bytes, aligned - h.bytes)
        || checksum(img, h.bytes) != get<u32>(img.header + 40)) { return false; }
    const auto used = h.count * Record_size;
    if (!zero_bytes(img.records + used, Table_size - used)) { return false; }
    usize packed = 0;
    u64 previous = 0;
    for (usize i = 0; i < h.count; ++i) {
        auto& obj = out.objects[i];
        const auto* line = img.records + i * Record_size;
        decode_record(line, obj.record);
        const auto& r = obj.record;
        if (r.id <= previous || !valid_record(r, line, h, packed)) { return false; }
        previous = r.id;
        obj.created = r.mtime;
        for (usize k = 0; k < r.size; ++k) { obj.bytes[k] = img.payload[packed + k]; }
        packed += r.size;
    }
    if (packed != h.bytes || !valid_tree(out, h.count)) { return false; }
    for (usize i = h.count; i < Max_objects; ++i) { out.objects[i].record.id = 0; }
    out.generation = h.generation;
    out.next_id = h.next_id;
    return true;
}

static const Object* next_sorted(const Snapshot& snap, u64 previous) noexcept
{
    const Object* chosen = nullptr;
    for (const auto& object : snap.objects) {
        const auto id = object.record.id;
        if (id > previous && (chosen == nullptr || id < chosen->record.id)) { chosen = &object; }
    }
    return chosen;
}

Header encode(const Snapshot& snap, Image& out) noexcept
{
    for (auto& b : out.header) { b = 0; }
    for (auto& b : out.records) { b = 0; }
    Header h{snap.generation, snap.next_id, 0, 0};
    u64 previous = 0;
    while (const auto* obj = next_sorted(snap, previous)) {
        encode_record(out.records + h.count * Record_size, obj->record, h.bytes);
        for (usize i = 0; i < obj->record.size; ++i) { out.payload[h.bytes + i] = obj->bytes[i]; }
        h.bytes += obj->record.size;
        ++h.count;
        previous = obj->record.id;
    }
    const usize aligned = (h.bytes + Sector - 1) / Sector * Sector;
    for (usize i = h.bytes; i < aligned; ++i) { out.payload[i] = 0; }
    for (usize i = 0; i < 8; ++i) { out.header[i] = static_cast<u8>(Magic[i]); }
    put(out.header + 8, u32{1});
    put(out.header + 12, static_cast<u32>(2 * Slot_sectors));
    put(out.header + 16, h.generation);
    put(out.header + 24, h.next_id);
    put(out.header + 32, static_cast<u32>(h.count));
    put(out.header + 36, static_cast<u32>(h.bytes));
    put(out.header + 40, checksum(out, h.bytes));
    return h;
}

} // namespace kernel::fs::data
