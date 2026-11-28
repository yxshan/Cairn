#include <kernel/fs/fs.hpp>

#include <kernel/lib/core_optional.hpp>

/**
 * @brief CPIO newc 归档的纯核心解析：读出一条条目、比较名字。
 *
 * @resp    按 newc 布局解出头部的 mode / filesize / namesize 三个字段、
 *          算出名字与数据在镜像里的偏移、判断是否已到 TRAILER，并按整名比较路径。
 * @nonresp 不做 I/O（镜像字节由调用方给出），不认识目录树与挂载点（那是 fs.cpp 的事），
 *          不解释 mode 的权限位之外的含义（只区分普通文件与目录）。
 * @onfail  失败经 lib::Result 的 Fs_err 返回：坏魔数、截断、名字过长。
 *          不 panic、不越界读；调用方必须处理（典型处理是当作归档损坏）。
 *
 * @warning 全程边界检查 —— 归档虽然是我们自己打的，
 *          但里面的数字仍然是数据，不是不变量。
 * @note 纯核心约束：不出现 volatile、内联汇编、分配，也不调用 arch:: / dev::，
 *       因此下面的断言能在宿主编译器上求值。
 * @see ADR-0019
 */

//  归档条目在 cpio 头里写下的 mtime。默认给一个固定值而不是 0：
//  ① 可复现构建（同一份源码两次构建的 initramfs 逐字节相同）；
//  ② 判据才能写"非零且像真实时间戳"。Makefile 会用 ARCHIVE_MTIME 覆盖它，
//  但 L1 门禁那套旗标不带 -D，所以这里必须有默认值，否则纯核心单独编译就断。
#ifndef CAIRN_ARCHIVE_MTIME
#define CAIRN_ARCHIVE_MTIME 1600000000u
#endif

namespace kernel::fs {

namespace {

[[nodiscard]] constexpr lib::u64 hex_nibble(lib::u8 c) noexcept
{
    if (c >= '0' && c <= '9') { return static_cast<lib::u64>(c - '0'); }
    if (c >= 'A' && c <= 'F') { return static_cast<lib::u64>(c - 'A' + 10); }
    if (c >= 'a' && c <= 'f') { return static_cast<lib::u64>(c - 'a' + 10); }
    return 0xFFFF;                       // 非法字符
}

//  读一个 8 位十六进制字段。非法字符返回 0xFFFF 哨兵，由调用方判 ——
// 之所以不让这个函数直接返回错误码：它还要能被 >15 的判定复用。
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

//  三个条件缺一不可：off 自身不越界、n 不越界、off+n 不溢出（加法可能回绕）。
// 只查最后一个是不够的 —— 回绕之后它反而会「成立」。
[[nodiscard]] constexpr bool fits(lib::Span<const lib::u8> s, lib::u64 off, lib::u64 n) noexcept
{
    return off <= s.size() && n <= s.size() && (off + n) <= s.size();
}

//  字段偏移：magic 6 字节，之后 13 个 8 位十六进制字段：
// ino=6  mode=14  mtime=46  filesize=54  …  namesize=94  check=102
// （初版把 namesize 写成 14 + 11*8 = 102 —— 那是 check，差一个字段。）
// 注释放在函数【外】是因为函数体里每一行都计入规模的棘轮。
constexpr lib::Result<Cpio_entry, Fs_err>
parse_impl(lib::Span<const lib::u8> img, lib::u64 off) noexcept
{
    // 先确认整个头都在镜像里再读字节：头是被逐字节索引的，越界读不会有任何提示。
    if (!fits(img, off, Cpio_header_size)) {
        return lib::Result<Cpio_entry, Fs_err>{ lib::unexpected(Fs_err::Truncated) };
    }
    if (img[off] != '0' || img[off + 1] != '7' || img[off + 2] != '0' ||
        img[off + 3] != '7' || img[off + 4] != '0' || img[off + 5] != '1') {
        return lib::Result<Cpio_entry, Fs_err>{ lib::unexpected(Fs_err::Bad_magic) };
    }

    Cpio_entry e{};
    lib::u64 mode = 0, mtime = 0, filesize = 0, namesize = 0;
    if (!read_hex8(img, off + 14 + 4 * 8, mtime) ||
        !read_hex8(img, off + 14, mode) ||
        !read_hex8(img, off + 14 + 5 * 8, filesize) ||
        !read_hex8(img, off + 14 + 10 * 8, namesize)) {
        return lib::Result<Cpio_entry, Fs_err>{ lib::unexpected(Fs_err::Bad_magic) };
    }

    // namesize 必须落在 (0, Cpio_max_name]：0 会让名字比较永远读不到内容，
    // 过大则说明这个字段根本不可能是我们打出来的（多半是解析偏了）。
    if (namesize == 0 || namesize > Cpio_max_name) {
        return lib::Result<Cpio_entry, Fs_err>{ lib::unexpected(Fs_err::Name_too_long) };
    }

    e.name_offset = off + Cpio_header_size;
    e.name_size   = namesize;
    /* 名字之后补齐到 4 字节（从头部起算，不是从名字起算） */
    const lib::u64 name_end = off + Cpio_header_size + namesize;
    e.data_offset = (name_end + 3) & ~3ull;
    e.data_size   = filesize;
    e.mode        = static_cast<lib::u32>(mode);

    // 名字与数据两段都要单独查：头合法不代表后面两段也在镜像里。
    if (!fits(img, e.name_offset, namesize)) {
        return lib::Result<Cpio_entry, Fs_err>{ lib::unexpected(Fs_err::Truncated) };
    }
    if (!fits(img, e.data_offset, filesize)) {
        return lib::Result<Cpio_entry, Fs_err>{ lib::unexpected(Fs_err::Truncated) };
    }

    /* 下一条目：数据之后补齐到 4 字节 */
    const lib::u64 next = (e.data_offset + filesize + 3) & ~3ull;
    //  名字是 "TRAILER!!!" 则结束（next_offset 记 0）。
    // 用 0 而不是 next 当结束标记：调用方只需判 0，不必认识这个魔名。
    const bool trailer = (namesize == 11 && img[e.name_offset] == 'T' &&
                          img[e.name_offset + 1] == 'R' && img[e.name_offset + 2] == 'A' &&
                          img[e.name_offset + 3] == 'I' && img[e.name_offset + 4] == 'L' &&
                          img[e.name_offset + 5] == 'E' && img[e.name_offset + 6] == 'R');
    e.next_offset = trailer ? 0 : next;
    e.mtime = static_cast<lib::u32>(mtime);
    return lib::Result<Cpio_entry, Fs_err>{ e };
}

constexpr bool name_eq_impl(lib::Span<const lib::u8> img, Cpio_entry const& e,
                            const char* path) noexcept
{
    lib::u64 i = 0;
    for (; i + 1 < e.name_size; ++i) {          // 名字里最后一个字节是 NUL
        const auto a = img[e.name_offset + i];
        const auto b = static_cast<lib::u8>(path[i]);
        // 两边都必须先有内容才算继续比较：一边先结束就是不等（含前缀的情形）。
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

//  编译期证明：解析器在最小归档与边界输入上的行为。
// 这些断言在宿主编译器上求值，因此解析一旦被改坏，编译就通不过。

namespace {

//  一个编译期的最小归档：/a.txt（内容 "abcd"）+ TRAILER。
// 用构造器而不是手写 248 个字符 —— 手写的第一版把字段长度数错了。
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
    put_hex8(a, CAIRN_ARCHIVE_MTIME);  // mtime：固定值（可复现构建），见 Makefile 的 ARCHIVE_MTIME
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

/* 名字匹配：边界要严 —— 前缀、多一字符、不同名都必须不匹配 */
static_assert(name_eq_impl(arc(), parse_impl(arc(), 0).value(), "/a.txt"));
static_assert(!name_eq_impl(arc(), parse_impl(arc(), 0).value(), "/a.tx"));
static_assert(!name_eq_impl(arc(), parse_impl(arc(), 0).value(), "/a.txtx"));
static_assert(!name_eq_impl(arc(), parse_impl(arc(), 0).value(), "/b.txt"));

/* TRAILER 的 next_offset 是 0 */
static_assert(parse_impl(arc(), 124).has_value());
static_assert(parse_impl(arc(), 124).value().next_offset == 0, "TRAILER 表示结束");

//  边界：坏 magic 与截断一律被拒 —— 两者必须区分开，
// 否则「归档损坏」与「读到半条记录」在上层无法分辨。
constexpr lib::u8 k_bad[110] = { 'X','7','0','7','0','1' };
static_assert(is_err(parse_impl({ k_bad, sizeof(k_bad) }, 0), Fs_err::Bad_magic));
constexpr lib::u8 k_short[8] = { '0','7','0','7','0','1','0','0' };
static_assert(is_err(parse_impl({ k_short, sizeof(k_short) }, 0), Fs_err::Truncated));

} // namespace kernel::fs
