#include <kernel/arch/layout.hpp>
#include <kernel/fs/fs.hpp>

/* fs 的副作用外壳：装载归档、按路径查找、读字节。*/

namespace kernel::fs {

namespace {

using lib::u64;

/* F4 的单一命名的所有者 */
constinit lib::Span<const lib::u8> g_img{};
constinit bool    g_mounted = false;
constinit lib::usize g_count = 0;

/* 走一遍归档：**同时验证它能被完整解析**。
 * 装载时就把坏归档挡掉，而不是等第一次 `open` 才发现。 */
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
        if (n > 64) { return false; }                     // 防御：不可能是无限的
    }
    if (count_out != nullptr) { *count_out = n; }
    return true;
}

} // namespace

void mount(lib::Span<const lib::u8> archive) noexcept
{
    g_img = archive;
    g_mounted = false;
    g_count = 0;

    lib::usize n = 0;
    if (!walk(&n)) { return; }        // 归档不合法 ⇒ 保持"未装载"
    g_count = n;
    g_mounted = true;
}

bool mounted() noexcept { return g_mounted; }
lib::usize entry_count() noexcept { return g_count; }

lib::Result<u64, Fs_err> open(const char* path) noexcept
{
    if (!g_mounted) { return lib::Result<u64, Fs_err>{ lib::unexpected(Fs_err::Not_mounted) }; }

    /* 覆盖层优先：同名时运行时新建的那个胜出，这就是"写既有归档文件"之外的
     * 正常路径（新建一个名字，或者读回刚写的内容）。 */
    const auto ov = overlay_open(path);
    if (ov.has_value()) { return ov; }

    u64 off = 0;
    for (;;) {
        const auto e = parse_cpio_entry(g_img, off);
        if (!e.has_value()) { return lib::Result<u64, Fs_err>{ lib::unexpected(e.error()) }; }
        if (e.value().next_offset == 0) { break; }        // TRAILER：没找到
        if (cpio_name_eq(g_img, e.value(), path)) {
            if (!cpio_is_regular(e.value().mode)) {
                return lib::Result<u64, Fs_err>{ lib::unexpected(Fs_err::Not_a_file) };
            }
            return lib::Result<u64, Fs_err>{ off };
        }
        off = e.value().next_offset;
    }
    return lib::Result<u64, Fs_err>{ lib::unexpected(Fs_err::No_entry) };
}

/* 归档里"名字等于 path"的条目，无论它是不是普通文件。
 * `open` 只认普通文件；目录的判断要用它。 */
[[nodiscard]] bool archive_has(const char* path) noexcept
{
    if (!g_mounted) { return false; }
    u64 off = 0;
    for (;;) {
        const auto e = parse_cpio_entry(g_img, off);
        if (!e.has_value()) { return false; }
        if (e.value().next_offset == 0) { return false; }
        if (cpio_name_eq(g_img, e.value(), path)) { return true; }
        off = e.value().next_offset;
    }
}

lib::Result<u64, Fs_err> size_of(u64 entry) noexcept
{
    if (overlay_is(entry)) {
        Overlay_info info{};
        if (!overlay_info(entry, &info)) {
            return lib::Result<u64, Fs_err>{ lib::unexpected(Fs_err::No_entry) };
        }
        return lib::Result<u64, Fs_err>{ info.size };
    }
    const auto e = parse_cpio_entry(g_img, entry);
    if (!e.has_value()) { return lib::Result<u64, Fs_err>{ lib::unexpected(e.error()) }; }
    return lib::Result<u64, Fs_err>{ e.value().data_size };
}

lib::u32 mtime_of(u64 entry) noexcept
{
    if (!overlay_is(entry)) { return 0; }
    Overlay_info info{};
    if (!overlay_info(entry, &info)) { return 0; }
    return info.mtime;
}

lib::Result<lib::u32, Fs_err> mode_of(u64 entry) noexcept
{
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
    if (overlay_is(entry)) {
        const auto s = overlay_span(entry);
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
    return lib::Result<lib::Span<const lib::u8>, Fs_err>{
        lib::Span<const lib::u8>{ g_img.data() + e.value().data_offset,
                                  static_cast<lib::usize>(e.value().data_size) } };
}

lib::Result<lib::usize, Fs_err> read_at(u64 entry, u64 off, void* dst, lib::usize n) noexcept
{
    if (overlay_is(entry)) { return overlay_read_at(entry, off, dst, n); }

    const auto e = parse_cpio_entry(g_img, entry);
    if (!e.has_value()) { return lib::Result<lib::usize, Fs_err>{ lib::unexpected(e.error()) }; }

    const u64 size = e.value().data_size;
    if (off >= size) { return lib::Result<lib::usize, Fs_err>{ static_cast<lib::usize>(0) }; }

    u64 want = n;
    if (off + want > size) { want = size - off; }

    const auto* const src = g_img.data() + e.value().data_offset + off;
    auto* const d = static_cast<lib::u8*>(dst);
    for (u64 i = 0; i < want; ++i) { d[i] = src[i]; }
    return lib::Result<lib::usize, Fs_err>{ static_cast<lib::usize>(want) };
}

bool name_at(lib::usize i, char* out, lib::usize cap) noexcept
{
    if (!g_mounted || cap == 0) { return false; }
    u64 off = 0;
    lib::usize k = 0;
    for (;;) {
        const auto e = parse_cpio_entry(g_img, off);
        if (!e.has_value()) { return false; }
        if (e.value().next_offset == 0) { return false; }
        if (k == i) {
            lib::usize w = 0;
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

/* ---- B2：目录视图的实现 ---- */

namespace {

/* 把 `path` 规范化成一个可比较的形式：去掉结尾的 '/'（根除外）。
 * 归档里的名字都是 `/x`、`/bin/echo` 这样的形式。 */
[[nodiscard]] lib::usize str_len(const char* s) noexcept
{
    lib::usize n = 0;
    while (s[n] != 0) { ++n; }
    return n;
}

[[nodiscard]] lib::usize norm_len(const char* path) noexcept
{
    lib::usize n = 0;
    while (path[n] != 0) { ++n; }
    while (n > 1 && path[n - 1] == '/') { --n; }
    return n;
}

[[nodiscard]] bool starts_with(const char* s, lib::usize slen,
                               const char* p, lib::usize plen) noexcept
{
    if (slen < plen) { return false; }
    for (lib::usize i = 0; i < plen; ++i) { if (s[i] != p[i]) { return false; } }
    return true;
}

} // namespace

bool is_dir(const char* path) noexcept
{
    if (!g_mounted) { return false; }
    const lib::usize plen = norm_len(path);
    if (plen == 1 && path[0] == '/') { return true; }          // 根恒存在

    /* 存在某个条目以 `path + "/"` 开头 ⇒ 它是目录 */
    char buf[Cpio_max_name]{};
    for (lib::usize i = 0; i < g_count; ++i) {
        if (!name_at(i, buf, sizeof(buf))) { continue; }
        if (!starts_with(buf, str_len(buf), path, plen)) { continue; }
        if (buf[plen] == '/') { return true; }
    }
    return false;
}

Dir_item dir_item(const char* dir, lib::u64 n) noexcept
{
    Dir_item out{};
    if (!g_mounted) { return out; }

    const lib::usize dlen = norm_len(dir);
    char buf[Cpio_max_name]{};
    lib::u64 seen = 0;

    for (lib::usize i = 0; i < g_count; ++i) {
        if (!name_at(i, buf, sizeof(buf))) { continue; }
        const lib::usize nlen = str_len(buf);

        /* 取 `dir` 之后的第一段 */
        const lib::usize skip = (dlen == 1 && dir[0] == '/') ? 1 : dlen + 1;
        if (nlen <= skip) { continue; }
        if (!starts_with(buf, nlen, dir, dlen)) { continue; }
        if (dlen == 1 && dir[0] == '/') { /* 根：`/x` ⇒ 从 1 开始 */ }
        else if (buf[dlen] != '/') { continue; }

        lib::usize e = skip;
        while (e < nlen && buf[e] != '/') { ++e; }
        const lib::usize clen = e - skip;
        if (clen == 0) { continue; }

        /* **去重**：这一段在**更早**的条目里出现过就跳过（v1 条目很少，O(n²) 可以） */
        bool dup = false;
        for (lib::usize j = 0; j < i && !dup; ++j) {
            char prev[Cpio_max_name]{};
            if (!name_at(j, prev, sizeof(prev))) { continue; }
            const lib::usize pl = str_len(prev);
            if (pl <= skip) { continue; }
            bool same_prefix = starts_with(prev, pl, dir, dlen);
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
            /* 是目录 ⇔ 它下面还有一层 */
            out.is_dir = (e < nlen && buf[e] == '/');
            out.valid  = true;
            return out;
        }
        ++seen;
    }

    /* 归档扫完之后剩下的编号继续分配给覆盖层条目：运行时新建的文件因此也能被
     * `ls` 看到。目录视图与查找视图的口径必须一致，否则"能打开但列不出来"。 */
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
        if (oe != olen) { continue; }               // 还有下一层，不是直接子项

        if (seen == n) {
            const lib::usize clen = olen - skip;
            for (lib::usize j = 0; j < clen && j + 1 < sizeof(out.name); ++j) {
                out.name[j] = oname[skip + j];
            }
            out.name[clen < sizeof(out.name) ? clen : sizeof(out.name) - 1] = 0;
            const auto osz = open(oname);
            out.size = (osz.has_value() && size_of(osz.value()).has_value())
                           ? size_of(osz.value()).value() : 0;
            out.is_dir = false;
            out.valid  = true;
            return out;
        }
        ++seen;
    }
    return out;
}

bool dir_path(lib::u64 id, char* out, lib::usize cap) noexcept
{
    if (!g_mounted || cap < 2) { return false; }
    if (id == 0) { out[0] = '/'; out[1] = 0; return true; }   // 根

    lib::u64 seen = 1;
    char buf[Cpio_max_name]{};
    for (lib::usize i = 0; i < g_count; ++i) {
        if (!name_at(i, buf, sizeof(buf))) { continue; }
        const lib::usize nlen = str_len(buf);
        for (lib::usize pos = 1; pos < nlen; ++pos) {
            if (buf[pos] != '/') { continue; }
            /* 前缀 [0,pos) 是一个目录；看它是否**更早**出现过 */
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
                for (lib::usize k = 0; k < pos && k + 1 < cap; ++k) { out[k] = buf[k]; }
                out[pos < cap ? pos : cap - 1] = 0;
                return true;
            }
            ++seen;
        }
    }
    return false;
}

lib::u64 dir_total() noexcept
{
    lib::u64 n = 0;
    char buf[Cpio_max_name]{};
    while (n < 64 && dir_path(n, buf, sizeof(buf))) { ++n; }
    return n;
}

} // namespace kernel::fs
