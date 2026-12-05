#include <kernel/arch/layout.hpp>
#include "internal.hpp"
#include "data.hpp"

/**
 * @brief 文件系统的副作用外壳：装载 CPIO 归档、按路径查找条目、读字节、列目录。
 *
 * @resp    持有归档镜像和装载状态，按路径定位卷与对象，
 *          根据对象身份把操作交给归档或 RAM 后端。
 * @nonresp CPIO 字节布局由纯核心解释，RAM 条目存储由覆盖层负责，
 *          能力检查与 errno 由 syscall 负责。
 * @onfail  失败经 lib::Result 的 Fs_err 返回：未装载、没有该条目、不是普通文件、镜像截断。
 *          不 panic。装载阶段就把坏归档挡掉：walk 失败即保持「未装载」，
 *          而不是等第一次 open 才发现。
 *
 * @invariant 归档镜像不被本文件改动 —— 写路径全部落在覆盖层。
 * @invariant 存在两个视图（查找与目录列举），两者对「有哪些名字」的口径必须一致，
 *            否则会出现「找得到却列不出来」这类不一致。
 * @see ADR-0014
 * @see ADR-0019
 */

namespace kernel::fs {

namespace {

using lib::u64;

template<class T>
using Fs_result = lib::Result<T, Fs_err>;

/* 单一命名的所有者：镜像、装载状态、条目数只能经本文件的接口改动。 */
constinit lib::Span<const lib::u8> g_img{};
constinit bool    g_mounted = false;
constinit lib::usize g_count = 0;

//  走一遍归档：同时验证它能被完整解析。
// 装载时就把坏归档挡掉，而不是等第一次 open 才发现 ——
// 后者的症状是「挂载成功但什么都打不开」，很难定位。
[[nodiscard]] bool walk(lib::usize* count_out) noexcept
{
    u64 off = 0;
    lib::usize n = 0;
    for (;;) {
        const auto e = parse_cpio_entry(g_img, off);
        if (!e.has_value()) { return false; }
        if (e.value().next_offset == 0) { break; }        // TRAILER
        off = e.value().next_offset;
        ++n;
        // 防御上界：偏移若因损坏而不前进，这个循环就不会终止。
        if (n > 64) { return false; }
    }
    if (count_out != nullptr) { *count_out = n; }
    return true;
}

} // namespace

void mount(lib::Span<const lib::u8> archive) noexcept
{
    // 先置未装载，再尝试走一遍：中途失败时状态必须落在「未装载」而不是旧镜像上。
    overlay_reset();
    g_img = archive;
    g_mounted = false;
    g_count = 0;

    lib::usize n = 0;
    if (!walk(&n)) { return; }        // 归档不合法，保持「未装载」
    g_count = n;
    g_mounted = true;
}

bool mounted() noexcept { return g_mounted; }
lib::usize entry_count() noexcept { return g_count; }

Fs_result<u64> open(const char* path) noexcept
{
    const auto node = lookup(path);
    if (!node.has_value()) { return lib::unexpected(node.error()); }
    if (node.value().kind != Node_kind::File) { return lib::unexpected(Fs_err::Not_a_file); }
    return node.value().id;
}

//  以下几项按「条目编号属于哪一层」分流：先问覆盖层，再落到归档镜像。
// 之所以要先问覆盖层：编号空间是共享的，同一个 u64 在两层的解释不同。
lib::Result<u64, Fs_err> size_of(u64 entry) noexcept
{
    if (data::owns(entry)) {
        const auto* obj = data::object(entry);
        if (obj == nullptr) { return lib::unexpected(Fs_err::No_entry); }
        return static_cast<u64>(obj->record.size);
    }
    if (overlay_is(entry)) {
        Overlay_info info{};
        if (!overlay_info(entry, &info)) {
            return lib::Result<u64, Fs_err>{ lib::unexpected(Fs_err::No_entry) };
        }
        return lib::Result<u64, Fs_err>{ info.size };
    }
    // 归档条目的编号就是偏移：再解析一次头，从中取 data_size。
    const auto e = parse_cpio_entry(g_img, entry);
    if (!e.has_value()) { return lib::Result<u64, Fs_err>{ lib::unexpected(e.error()) }; }
    return lib::Result<u64, Fs_err>{ e.value().data_size };
}

//  归档条目的 mtime 在 v1 里恒为 0（归档没记这个字段）；
// 只有覆盖层条目才有真正的修改时间。
lib::u32 mtime_of(u64 entry) noexcept
{
    if (data::owns(entry)) {
        const auto* obj = data::object(entry);
        return obj == nullptr ? 0 : obj->record.mtime;
    }
    if (overlay_is(entry)) {
        Overlay_info info{};
        if (!overlay_info(entry, &info)) { return 0; }
        return info.mtime;
    }
    const auto e = parse_cpio_entry(g_img, entry);
    if (!e.has_value()) { return 0; }
    return e.value().mtime;
}

lib::Result<lib::u32, Fs_err> mode_of(u64 entry) noexcept
{
    if (data::owns(entry)) {
        const auto* obj = data::object(entry);
        if (obj == nullptr) { return lib::unexpected(Fs_err::No_entry); }
        const lib::u32 type = obj->record.kind == data::Directory ? 0040000u : 0100000u;
        return type | obj->record.mode;
    }
    if (overlay_is(entry)) {
        Overlay_info info{};
        if (!overlay_info(entry, &info)) {
            return lib::Result<lib::u32, Fs_err>{ lib::unexpected(Fs_err::No_entry) };
        }
        return lib::Result<lib::u32, Fs_err>{ info.mode };
    }
    const auto e = parse_cpio_entry(g_img, entry);
    if (!e.has_value()) { return lib::Result<lib::u32, Fs_err>{ lib::unexpected(e.error()) }; }
    return lib::Result<lib::u32, Fs_err>{ e.value().mode };
}

lib::Result<lib::Span<const lib::u8>, Fs_err> entry_span(u64 entry) noexcept
{
    if (data::owns(entry)) {
        const auto* obj = data::object(entry);
        if (obj == nullptr) { return lib::unexpected(Fs_err::No_entry); }
        if (obj->record.kind != data::File) { return lib::unexpected(Fs_err::Is_dir); }
        return lib::Span<const lib::u8>{obj->bytes, obj->record.size};
    }
    if (overlay_is(entry)) {
        const auto s = overlay_span(entry);
        // 覆盖层用空 span 表示「没有这个条目」：这里必须翻译成错误，不能把空当合法内容。
        if (s.data() == nullptr) {
            return lib::Result<lib::Span<const lib::u8>, Fs_err>{
                lib::unexpected(Fs_err::No_entry) };
        }
        return lib::Result<lib::Span<const lib::u8>, Fs_err>{ s };
    }
    const auto e = parse_cpio_entry(g_img, entry);
    if (!e.has_value()) {
        return lib::Result<lib::Span<const lib::u8>, Fs_err>{ lib::unexpected(e.error()) };
    }
    // 归档条目的内容区是镜像里的一段：直接给 span，不做拷贝。
    return lib::Result<lib::Span<const lib::u8>, Fs_err>{
        lib::Span<const lib::u8>{ g_img.data() + e.value().data_offset,
                                  static_cast<lib::usize>(e.value().data_size) } };
}

lib::Result<lib::usize, Fs_err> read_at(u64 entry, u64 off, void* dst, lib::usize n) noexcept
{
    if (overlay_is(entry)) { return overlay_read_at(entry, off, dst, n); }
    if (data::owns(entry)) {
        const auto span = entry_span(entry);
        if (!span.has_value()) { return lib::unexpected(span.error()); }
        if (off >= span.value().size()) { return lib::usize{0}; }
        if (n > span.value().size() - off) { n = span.value().size() - off; }
        for (lib::usize i = 0; i < n; ++i) { static_cast<lib::u8*>(dst)[i] = span.value()[off+i]; }
        return n;
    }

    const auto e = parse_cpio_entry(g_img, entry);
    if (!e.has_value()) { return lib::Result<lib::usize, Fs_err>{ lib::unexpected(e.error()) }; }

    const u64 size = e.value().data_size;
    // 起点已在末尾之后：这是合法的「读到 EOF」，回 0 而不是错误。
    if (off >= size) { return lib::Result<lib::usize, Fs_err>{ static_cast<lib::usize>(0) }; }

    //  先夹紧请求长度再取指针：越界读比少读严重得多，
    // 而这里的 off 来自用户态，不能假定它落在范围内。
    u64 want = n;
    if (off + want > size) { want = size - off; }

    const auto* const src = g_img.data() + e.value().data_offset + off;
    auto* const d = static_cast<lib::u8*>(dst);
    for (u64 i = 0; i < want; ++i) { d[i] = src[i]; }
    return lib::Result<lib::usize, Fs_err>{ static_cast<lib::usize>(want) };
}

bool hold_file(u64 entry) noexcept
{
    if (data::owns(entry)) { return data::hold_file(entry); }
    if (overlay_is(entry)) { return overlay_hold_file(entry); }
    const auto mode = mode_of(entry);
    return mode.has_value() && cpio_is_regular(mode.value());
}

void drop_file(u64 entry) noexcept
{
    if (data::owns(entry)) { data::drop_file(entry); }
    else if (overlay_is(entry)) { overlay_drop_file(entry); }
}

u64 file_links(u64 entry) noexcept
{
    if (data::owns(entry)) { return data::links(entry); }
    return overlay_is(entry) && !overlay_linked(entry) ? 0 : 1;
}

//  逐个条目取名字（按归档顺序），把编号 i 的名字拷进 out。
// 越界、未装载、名字太长都返回 false；截断时保证 out 仍以 NUL 结尾。
bool name_at(lib::usize i, char* out, lib::usize cap) noexcept
{
    // cap 为 0 时连 NUL 都放不下：直接拒绝，不去写 out[0]。
    if (!g_mounted || cap == 0) { return false; }
    u64 off = 0;
    lib::usize k = 0;
    for (;;) {
        const auto e = parse_cpio_entry(g_img, off);
        if (!e.has_value()) { return false; }
        if (e.value().next_offset == 0) { return false; }
        if (k == i) {
            lib::usize w = 0;
            // 两个上界都要：名字自身长度（末尾的 NUL 不拷），以及调用方缓冲区。
            for (; w + 1 < e.value().name_size && w + 1 < cap; ++w) {
                out[w] = static_cast<char>(g_img[e.value().name_offset + w]);
            }
            out[w] = 0;
            return true;
        }
        off = e.value().next_offset;
        ++k;
    }
}

/* ---- 目录视图：把归档里的路径前缀投影成「目录 + 直接子项」 ---- */

namespace {

//  把 path 规范化成一个可比较的形式：去掉结尾的 '/'（根除外）。
// 归档里的名字都是 /x、/bin/echo 这样的形式。
[[nodiscard]] lib::usize str_len(const char* s) noexcept
{
    lib::usize n = 0;
    while (s[n] != 0) { ++n; }
    return n;
}

//  先求长度，再把结尾的斜杠去掉；n > 1 这个条件是「根 / 不能被削成空串」。
// 削多了会把根当成空路径，于是任何名字都以它开头。
[[nodiscard]] lib::usize norm_len(const char* path) noexcept
{
    lib::usize n = 0;
    while (path[n] != 0) { ++n; }
    while (n > 1 && path[n - 1] == '/') { --n; }
    return n;
}

/* 先比长度再逐字符比：长度不够时不能读 p[i]，那是越界读。 */
[[nodiscard]] bool starts_with(const char* s, lib::usize slen,
                               const char* p, lib::usize plen) noexcept
{
    if (slen < plen) { return false; }
    for (lib::usize i = 0; i < plen; ++i) { if (s[i] != p[i]) { return false; } }
    return true;
}

//  归档里 path 是不是一个目录（有没有以 path + "/" 开头的条目）。
[[nodiscard]] bool archive_dir(const char* path, lib::usize plen) noexcept
{
    char buf[Cpio_max_name]{};
    for (lib::usize i = 0; i < g_count; ++i) {
        if (!name_at(i, buf, sizeof(buf))) { continue; }
        const lib::usize nlen = str_len(buf);
        // 名字不比目录名长就不可能是它的子项，先挡掉。
        if (nlen <= plen) { continue; }
        if (!starts_with(buf, nlen, path, plen)) { continue; }
        // 前缀之后必须正好是 '/'：/binfoo 不能被当成 /bin 的子项。
        if (buf[plen] == '/') { return true; }
    }
    return false;
}

// 前缀须匹配完整路径段。当前路径语法保留内部斜杠。
[[nodiscard]] bool is_data_path(const char* path) noexcept
{
    while (path[0] == '/' && path[1] == '/') { ++path; }
    return starts_with(path, str_len(path), "/data", 5)
        && (path[5] == 0 || path[5] == '/');
}

[[nodiscard]] lib::usize parent_length(const char* path) noexcept
{
    auto end = norm_len(path);
    while (end > 1 && path[end - 1] != '/') { --end; }
    return end > 1 ? end - 1 : 1;
}

[[nodiscard]] Fs_result<Node> archive_directory(const char* path, lib::usize len) noexcept
{
    char name[Max_path]{};
    for (u64 id = 1; dir_path(id, name, sizeof(name)); ++id) {
        if (str_len(name) == len && starts_with(name, len, path, len)) {
            return Node{id, Node_kind::Directory, true};
        }
    }
    return lib::unexpected(Fs_err::No_entry);
}

[[nodiscard]] Fs_result<Node> archive_node(const char* path) noexcept
{
    const auto len = norm_len(path);
    if (archive_dir(path, len)) { return archive_directory(path, len); }
    for (u64 off = 0;;) {
        const auto e = parse_cpio_entry(g_img, off);
        if (!e.has_value()) { return lib::unexpected(e.error()); }
        if (e.value().next_offset == 0) { return lib::unexpected(Fs_err::No_entry); }
        if (cpio_name_eq(g_img, e.value(), path)) {
            const auto kind = cpio_is_regular(e.value().mode) ? Node_kind::File : Node_kind::Other;
            return Node{off, kind, true};
        }
        off = e.value().next_offset;
    }
}

} // namespace

Fs_result<Node> lookup(const char* path) noexcept
{
    if (!g_mounted) { return lib::unexpected(Fs_err::Not_mounted); }
    if (is_data_path(path)) { return data::lookup(path); }
    if (norm_len(path) == 1 && path[0] == '/') { return Node{0, Node_kind::Directory, false}; }

    const auto ram = overlay_open(path);
    if (!ram.has_value()) { return archive_node(path); }
    Overlay_info info{};
    if (!overlay_info(ram.value(), &info)) { return lib::unexpected(Fs_err::No_entry); }
    return Node{ram.value(), info.is_dir ? Node_kind::Directory : Node_kind::File, false};
}

Fs_result<Node> lookup_parent(const char* path) noexcept
{
    char parent[Max_path]{};
    const auto len = parent_length(path);
    for (lib::usize i = 0; i < len; ++i) { parent[i] = path[i]; }
    const auto node = lookup(parent);
    if (node.has_value() && node.value().kind != Node_kind::Directory) {
        return lib::unexpected(Fs_err::No_entry);
    }
    return node;
}

Fs_result<u64> create(const char* path, Node_kind kind, lib::u32 mode, lib::u32 now) noexcept
{
    const auto node = lookup(path);
    if (node.has_value()) { return lib::unexpected(Fs_err::Exists); }
    if (node.error() != Fs_err::No_entry) { return lib::unexpected(node.error()); }
    const auto parent = lookup_parent(path);
    if (!parent.has_value()) { return lib::unexpected(parent.error()); }
    if (parent.value().read_only) { return lib::unexpected(Fs_err::Read_only); }
    if (data::owns(parent.value().id)) {
        return data::create(path, parent.value().id, kind, mode, now);
    }
    if (kind == Node_kind::Directory) { return overlay_mkdir(path, mode, now); }
    if (kind == Node_kind::File) { return overlay_create(path, mode, now); }
    return lib::unexpected(Fs_err::Not_a_file);
}

void cancel_create(const char* path, u64 id) noexcept
{
    if (data::owns(id)) { data::cancel_create(id); }
    else { (void)remove(path, Node_kind::File); }
}

Fs_result<lib::Unit> remove(const char* path, Node_kind kind) noexcept
{
    const auto node = lookup(path);
    if (!node.has_value()) { return lib::unexpected(node.error()); }
    const bool dir = node.value().kind == Node_kind::Directory;
    if (kind == Node_kind::Directory && !dir) { return lib::unexpected(Fs_err::Not_directory); }
    if (kind != Node_kind::Directory && dir) { return lib::unexpected(Fs_err::Is_dir); }
    if (dir && (node.value().id == 0 || node.value().id == data::Root)) {
        return lib::unexpected(Fs_err::Busy);
    }
    if (data::owns(node.value().id)) { return data::remove(node.value().id); }
    if (node.value().read_only) { return lib::unexpected(Fs_err::Read_only); }
    return overlay_unlink(path);
}

static Fs_result<lib::Unit> rename_data(const char* from, const char* to) noexcept
{
    const auto source = lookup(from);
    if (!source.has_value()) { return lib::unexpected(source.error()); }
    if (source.value().kind == Node_kind::Directory) { return lib::unexpected(Fs_err::Is_dir); }
    const auto target = lookup(to);
    if (target.has_value()) {
        if (target.value().id == source.value().id) { return lib::Unit{}; }
        const auto err = target.value().kind == Node_kind::Directory ? Fs_err::Is_dir : Fs_err::Exists;
        return lib::unexpected(err);
    }
    if (target.error() != Fs_err::No_entry) { return lib::unexpected(target.error()); }
    const auto parent = lookup_parent(to);
    if (!parent.has_value()) { return lib::unexpected(parent.error()); }
    return data::rename(source.value().id, parent.value().id, to);
}

Fs_result<lib::Unit> rename(const char* from, const char* to) noexcept
{
    const bool from_data = is_data_path(from);
    const bool to_data = is_data_path(to);
    if ((from_data || to_data) && !data::mounted()) {
        return lib::unexpected(Fs_err::Unmounted_volume);
    }
    if (from_data != to_data) { return lib::unexpected(Fs_err::Cross_directory); }
    if (from_data) { return rename_data(from, to); }
    const auto parent = lookup_parent(to);
    if (!parent.has_value()) { return lib::unexpected(parent.error()); }
    const auto len = parent_length(from);
    if (len != parent_length(to) || !starts_with(from, len, to, len)) {
        return lib::unexpected(Fs_err::Cross_directory);
    }
    const auto source = lookup(from);
    if (!source.has_value()) { return lib::unexpected(source.error()); }
    if (source.value().kind == Node_kind::Directory) { return lib::unexpected(Fs_err::Is_dir); }
    if (source.value().read_only || parent.value().read_only) {
        return lib::unexpected(Fs_err::Read_only);
    }
    const auto target = lookup(to);
    if (target.has_value()) {
        if (target.value().kind == Node_kind::Directory) { return lib::unexpected(Fs_err::Is_dir); }
        if (target.value().read_only) { return lib::unexpected(Fs_err::Read_only); }
    } else if (target.error() != Fs_err::No_entry) {
        return lib::unexpected(target.error());
    }
    return overlay_rename(from, to);
}

Fs_result<lib::usize> write_at(u64 entry, u64 off, const void* src, lib::usize n) noexcept
{
    if (data::owns(entry)) { return data::write(entry, off, src, n); }
    if (!overlay_is(entry)) { return lib::unexpected(Fs_err::Read_only); }
    return overlay_write(entry, off, src, n);
}

Fs_result<lib::Unit> truncate(u64 entry) noexcept
{
    if (data::owns(entry)) { return data::truncate(entry); }
    if (!overlay_is(entry)) { return lib::unexpected(Fs_err::Read_only); }
    return overlay_truncate(entry);
}

Fs_result<lib::Unit> set_mtime(u64 entry, lib::u32 now) noexcept
{
    if (data::owns(entry)) { return data::set_mtime(entry, now); }
    if (!overlay_is(entry)) { return lib::unexpected(Fs_err::Read_only); }
    return overlay_set_mtime(entry, now);
}

Fs_result<lib::Unit> sync(u64 id, Node_kind kind) noexcept
{
    if (data::owns(id)) { return data::sync(id, kind); }
    if (kind == Node_kind::Directory) {
        char path[Max_path]{};
        if (!dir_path(id, path, sizeof(path))) { return lib::unexpected(Fs_err::No_entry); }
    } else {
        const auto mode = mode_of(id);
        if (!mode.has_value() || !cpio_is_regular(mode.value())) {
            return lib::unexpected(Fs_err::No_entry);
        }
    }
    // 现有卷是归档和 RAM；待 N5 接入可持久化卷后在此按对象身份分流。
    return lib::unexpected(Fs_err::Sync_unsupported);
}

Dir_item dir_item(const char* dir, lib::u64 n) noexcept
{
    if (is_data_path(dir)) { return data::dir_item(dir, n); }
    Dir_item out{};
    if (!g_mounted) { return out; }

    const lib::usize dlen = norm_len(dir);
    char buf[Cpio_max_name]{};
    lib::u64 seen = 0;

    for (lib::usize i = 0; i < g_count; ++i) {
        if (!name_at(i, buf, sizeof(buf)) || is_data_path(buf)) { continue; }
        const lib::usize nlen = str_len(buf);

        //  取 dir 之后的第一段：从目录名之后开始。根目录特殊 ——
        // 它自己没有名字，所以从 1 开始（跳过开头的 '/'）。
        const lib::usize skip = (dlen == 1 && dir[0] == '/') ? 1 : dlen + 1;
        if (nlen <= skip) { continue; }
        if (!starts_with(buf, nlen, dir, dlen)) { continue; }
        if (dlen == 1 && dir[0] == '/') { /* 根：/x 从 1 开始 */ }
        else if (buf[dlen] != '/') { continue; }    // 必须是完整的目录边界

        // 第一段结束于下一个 '/' 或名字末尾。
        lib::usize e = skip;
        while (e < nlen && buf[e] != '/') { ++e; }
        const lib::usize clen = e - skip;
        if (clen == 0) { continue; }                // 空段（例如 //x）不列

        //  去重：这一段在更早的条目里出现过就跳过（v1 条目很少，平方级可以接受）。
        // 之所以必须去重：同一个子项在多个条目里都会以同一前缀出现，
        // 不去重的话同一个名字会被列出多次。
        bool dup = false;
        for (lib::usize j = 0; j < i && !dup; ++j) {
            char prev[Cpio_max_name]{};
            if (!name_at(j, prev, sizeof(prev))) { continue; }
            const lib::usize pl = str_len(prev);
            if (pl <= skip) { continue; }
            bool same_prefix = starts_with(prev, pl, dir, dlen);
            // 根目录没有边界字符可查，其余情形必须查到 '/' 才算同前缀。
            if (same_prefix && !(dlen == 1 && dir[0] == '/')) { same_prefix = (prev[dlen] == '/'); }
            if (!same_prefix) { continue; }
            lib::usize pe = skip;
            while (pe < pl && prev[pe] != '/') { ++pe; }
            if ((pe - skip) == clen && starts_with(prev + skip, clen, buf + skip, clen)) { dup = true; }
        }
        if (dup) { continue; }

        if (seen == n) {
            for (lib::usize k = 0; k < clen && k + 1 < sizeof(out.name); ++k) {
                out.name[k] = buf[skip + k];
            }
            out.name[clen < sizeof(out.name) ? clen : sizeof(out.name) - 1] = 0;
            out.size = size_of(i).has_value() ? size_of(i).value() : 0;
            out.is_dir = (e < nlen && buf[e] == '/');
            out.valid  = true;
            return out;
        }
        ++seen;
    }

    char oname[Cpio_max_name]{};
    const lib::u64 ov_n = overlay_total();
    for (lib::u64 k = 0; k < ov_n; ++k) {
        if (!overlay_name_at(k, oname, sizeof(oname))) { continue; }
        const lib::usize olen = str_len(oname);
        const lib::usize skip = (dlen == 1 && dir[0] == '/') ? 1 : dlen + 1;
        if (olen <= skip) { continue; }
        if (!starts_with(oname, olen, dir, dlen)) { continue; }
        if (!(dlen == 1 && dir[0] == '/') && oname[dlen] != '/') { continue; }

        lib::usize oe = skip;
        while (oe < olen && oname[oe] != '/') { ++oe; }
        // 与归档侧相反：覆盖层这里只列直接子项，所以名字里不能再有下一层。
        if (oe != olen) { continue; }

        if (seen == n) {
            const lib::usize clen = olen - skip;
            for (lib::usize j = 0; j < clen && j + 1 < sizeof(out.name); ++j) {
                out.name[j] = oname[skip + j];
            }
            out.name[clen < sizeof(out.name) ? clen : sizeof(out.name) - 1] = 0;
            const auto osz = open(oname);
            out.size = (osz.has_value() && size_of(osz.value()).has_value())
                           ? size_of(osz.value()).value() : 0;
            //  覆盖层里显式建过的目录要报成 `DT_DIR` 类型 —— 写死 false 的话
            // ls -l 会把目录显示成普通文件，而「它是目录」这件事只能靠 stat。
            out.is_dir = overlay_is_dir(oname);
            out.valid  = true;
            return out;
        }
        ++seen;
    }
    if (dlen == 1 && dir[0] == '/' && seen == n && data::mounted()) {
        return Dir_item{"data", 0, true, true};
    }
    return out;
}

// 归档目录由不可变的路径顺序标识。RAM 目录用自己的带代数身份。
bool dir_path(lib::u64 id, char* out, lib::usize cap) noexcept
{
    // cap < 2 时连根目录的 "/" 加 NUL 都放不下。
    if (!g_mounted || cap < 2) { return false; }
    if (id == 0) { out[0] = '/'; out[1] = 0; return true; }   // 根
    if (data::owns(id)) { return data::dir_path(id, out, cap); }
    if (overlay_is(id)) { return overlay_dir_path(id, out, cap); }

    lib::u64 seen = 1;
    char buf[Cpio_max_name]{};
    for (lib::usize i = 0; i < g_count; ++i) {
        if (!name_at(i, buf, sizeof(buf))) { continue; }
        const lib::usize nlen = str_len(buf);
        for (lib::usize pos = 1; pos < nlen; ++pos) {
            if (buf[pos] != '/') { continue; }
            /* 前缀 [0,pos) 是一个目录；看它是否更早出现过 */
            bool dup = false;
            for (lib::usize j = 0; j < i && !dup; ++j) {
                char prev[Cpio_max_name]{};
                if (!name_at(j, prev, sizeof(prev))) { continue; }
                if (str_len(prev) <= pos) { continue; }
                if (!starts_with(prev, pos, buf, pos)) { continue; }
                if (prev[pos] != '/') { continue; }             // 必须也是 '/' 边界
                dup = true;
            }
            if (dup) { continue; }
            if (seen == id) {
                // 拷贝 pos 个字符并补 NUL：cap 已保证至少 2 字节。
                for (lib::usize k = 0; k < pos && k + 1 < cap; ++k) { out[k] = buf[k]; }
                out[pos < cap ? pos : cap - 1] = 0;
                return true;
            }
            ++seen;
        }
    }

    return false;
}

} // namespace kernel::fs
