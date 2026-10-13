#include <kernel/fs/fs.hpp>

#include <kernel/lib/core_optional.hpp>

/* fs 的纯核心：CPIO newc 的解析（F1）。
 * 全程边界检查 —— 归档虽然是我们自己打的，但**数字仍然是数据**，不是不变量。*/

namespace kernel::fs {

namespace {

[[nodiscard]] constexpr lib::u64 hex_nibble(lib::u8 c) noexcept
{
    if (c >= '0' && c <= '9') { return static_cast<lib::u64>(c - '0'); }
    if (c >= 'A' && c <= 'F') { return static_cast<lib::u64>(c - 'A' + 10); }
    if (c >= 'a' && c <= 'f') { return static_cast<lib::u64>(c - 'a' + 10); }
    return 0xFFFF;                       // 非法字符
}

/* 读一个 8 位十六进制字段。非法字符返回 `0xFFFF...` 的哨兵，由调用方判。 */
[[nodiscard]] constexpr bool read_hex8(lib::Span<const lib::u8> img, lib::u64 off,
                                       lib::u64& out) noexcept
{
    lib::u64 v = 0;
    for (lib::u64 i = 0; i < 8; ++i) {
        const lib::u64 nib = hex_nibble(img[off + i]);
        if (nib > 15) { return false; }
        v = (v << 4) | nib;
    }
    out = v;
    return true;
}

[[nodiscard]] constexpr bool fits(lib::Span<const lib::u8> s, lib::u64 off, lib::u64 n) noexcept
{
    return off <= s.size() && n <= s.size() && (off + n) <= s.size();
}

constexpr lib::Result<Cpio_entry, Fs_err>
parse_impl(lib::Span<const lib::u8> img, lib::u64 off) noexcept
{
    if (!fits(img, off, Cpio_header_size)) {
        return lib::Result<Cpio_entry, Fs_err>{ lib::unexpected(Fs_err::Truncated) };
    }
    if (img[off] != '0' || img[off + 1] != '7' || img[off + 2] != '0' ||
        img[off + 3] != '7' || img[off + 4] != '0' || img[off + 5] != '1') {
        return lib::Result<Cpio_entry, Fs_err>{ lib::unexpected(Fs_err::Bad_magic) };
    }

    Cpio_entry e{};
    lib::u64 mode = 0, filesize = 0, namesize = 0;
    /* 字段偏移：magic 6 字节，之后 13 个 8 位十六进制字段。
     *   ino=6  mode=14  …  filesize=54  …  namesize=94  check=102
     * （初版把 namesize 写成 `14 + 11*8 = 102` —— 那是 `check`，差一个字段。） */
    if (!read_hex8(img, off + 14, mode) ||
        !read_hex8(img, off + 14 + 5 * 8, filesize) ||
        !read_hex8(img, off + 14 + 10 * 8, namesize)) {
        return lib::Result<Cpio_entry, Fs_err>{ lib::unexpected(Fs_err::Bad_magic) };
    }

    if (namesize == 0 || namesize > Cpio_max_name) {
        return lib::Result<Cpio_entry, Fs_err>{ lib::unexpected(Fs_err::Name_too_long) };
    }

    e.name_offset = off + Cpio_header_size;
    e.name_size   = namesize;
    /* 名字之后补齐到 4 字节（从**头**起算） */
    const lib::u64 name_end = off + Cpio_header_size + namesize;
    e.data_offset = (name_end + 3) & ~3ull;
    e.data_size   = filesize;
    e.mode        = static_cast<lib::u32>(mode);

    if (!fits(img, e.name_offset, namesize)) {
        return lib::Result<Cpio_entry, Fs_err>{ lib::unexpected(Fs_err::Truncated) };
    }
    if (!fits(img, e.data_offset, filesize)) {
        return lib::Result<Cpio_entry, Fs_err>{ lib::unexpected(Fs_err::Truncated) };
    }

    /* 下一条目：数据之后补齐到 4 字节 */
    const lib::u64 next = (e.data_offset + filesize + 3) & ~3ull;
    /* 名字是 "TRAILER!!!" ⇒ 结束（`next_offset` 记 0） */
    const bool trailer = (namesize == 11 && img[e.name_offset] == 'T' &&
                          img[e.name_offset + 1] == 'R' && img[e.name_offset + 2] == 'A' &&
                          img[e.name_offset + 3] == 'I' && img[e.name_offset + 4] == 'L' &&
                          img[e.name_offset + 5] == 'E' && img[e.name_offset + 6] == 'R');
    e.next_offset = trailer ? 0 : next;
    return lib::Result<Cpio_entry, Fs_err>{ e };
}

constexpr bool name_eq_impl(lib::Span<const lib::u8> img, Cpio_entry const& e,
                            const char* path) noexcept
{
    lib::u64 i = 0;
    for (; i + 1 < e.name_size; ++i) {          // 名字里最后一个字节是 NUL
        const auto a = img[e.name_offset + i];
        const auto b = static_cast<lib::u8>(path[i]);
        if (b == 0 || a != b) { return false; }
    }
    return path[i] == 0;                        // 两边同时到末尾
}

} // namespace

lib::Result<Cpio_entry, Fs_err>
parse_cpio_entry(lib::Span<const lib::u8> img, lib::u64 off) noexcept
{
    return parse_impl(img, off);
}

bool cpio_name_eq(lib::Span<const lib::u8> img, Cpio_entry const& e, const char* path) noexcept
{
    return name_eq_impl(img, e, path);
}

/* ================= F2：纯粹性由 static_assert 证明 ================= */

namespace {

/* 一个**编译期的**最小归档：`/a.txt`（内容 "abcd"）+ TRAILER。
 * 用构造器而不是手写 248 个字符 —— 手写的第一版把字段长度数错了。 */
struct Arc {
    lib::u8  b[256]{};   // 248 字节的归档 + 余量
    lib::u64 n = 0;
};

constexpr void put(Arc& a, lib::u8 c) noexcept { if (a.n < sizeof(a.b)) { a.b[a.n] = c; ++a.n; } }

constexpr void put_str(Arc& a, const char* s) noexcept
{
    for (lib::u64 i = 0; s[i] != 0; ++i) { put(a, static_cast<lib::u8>(s[i])); }
}

constexpr void put_hex8(Arc& a, lib::u64 v) noexcept
{
    for (int i = 7; i >= 0; --i) {
        const lib::u64 nib = (v >> (i * 4)) & 0xF;
        put(a, static_cast<lib::u8>(nib < 10 ? ('0' + nib) : ('A' + nib - 10)));
    }
}

constexpr void align4(Arc& a) noexcept { while ((a.n % 4) != 0) { put(a, 0); } }

constexpr void put_header(Arc& a, lib::u64 ino, lib::u64 mode, lib::u64 size,
                          lib::u64 namesize) noexcept
{
    put_str(a, "070701");
    put_hex8(a, ino);
    put_hex8(a, mode);
    put_hex8(a, 0);                 // uid
    put_hex8(a, 0);                 // gid
    put_hex8(a, 1);                 // nlink
    put_hex8(a, 0);                 // mtime
    put_hex8(a, size);
    put_hex8(a, 0); put_hex8(a, 0); // devmajor, devminor
    put_hex8(a, 0); put_hex8(a, 0); // rdevmajor, rdevminor
    put_hex8(a, namesize);
    put_hex8(a, 0);                 // check
}

constexpr Arc build_archive() noexcept
{
    Arc a{};
    put_header(a, 1, 0o100644, 4, 7);
    put_str(a, "/a.txt"); put(a, 0);
    align4(a);
    put_str(a, "abcd");
    align4(a);

    put_header(a, 0, 0, 0, 11);
    put_str(a, "TRAILER!!!"); put(a, 0);
    align4(a);
    return a;
}

constexpr Arc k_arc = build_archive();
constexpr lib::Span<const lib::u8> arc() noexcept { return { k_arc.b, k_arc.n }; }

template <typename T>
constexpr bool is_err(lib::Result<T, Fs_err> const& r, Fs_err e) noexcept
{
    return !r.has_value() && r.error() == e;
}

} // namespace

static_assert(k_arc.n == 124 + 124, "归档长度应当是两条记录各 124 字节");
static_assert(parse_impl(arc(), 0).has_value(), "最小归档的第一个条目应当解析成功");
static_assert(parse_impl(arc(), 0).value().data_size == 4);
static_assert(parse_impl(arc(), 0).value().name_size == 7);
static_assert(parse_impl(arc(), 0).value().data_offset == 120, "名字之后要补齐到 4 字节");
static_assert(parse_impl(arc(), 0).value().next_offset == 124, "内容之后要补齐到 4 字节");
static_assert(cpio_is_regular(0o100644), "普通文件");
static_assert(!cpio_is_regular(0o040755), "目录不是普通文件");

/* 名字匹配：**边界要严** —— 前缀、多一字符、不同名都必须不匹配 */
static_assert(name_eq_impl(arc(), parse_impl(arc(), 0).value(), "/a.txt"));
static_assert(!name_eq_impl(arc(), parse_impl(arc(), 0).value(), "/a.tx"));
static_assert(!name_eq_impl(arc(), parse_impl(arc(), 0).value(), "/a.txtx"));
static_assert(!name_eq_impl(arc(), parse_impl(arc(), 0).value(), "/b.txt"));

/* TRAILER 的 `next_offset` 是 0 */
static_assert(parse_impl(arc(), 124).has_value());
static_assert(parse_impl(arc(), 124).value().next_offset == 0, "TRAILER 表示结束");

/* 边界：**坏 magic / 截断一律被拒** */
constexpr lib::u8 k_bad[110] = { 'X','7','0','7','0','1' };
static_assert(is_err(parse_impl({ k_bad, sizeof(k_bad) }, 0), Fs_err::Bad_magic));
constexpr lib::u8 k_short[8] = { '0','7','0','7','0','1','0','0' };
static_assert(is_err(parse_impl({ k_short, sizeof(k_short) }, 0), Fs_err::Truncated));

} // namespace kernel::fs
