#include <kernel/vm/elf.hpp>

/* vm 的纯核心：ELF64 头与程序头的解析（F1）。
 * 全程**边界检查** —— 头里的数字是外部输入，一个都不能信（S4.4）。*/

namespace kernel::vm {

namespace {

[[nodiscard]] constexpr lib::u16 rd_u16(lib::Span<const lib::u8> s, lib::u64 off) noexcept
{
    return static_cast<lib::u16>(static_cast<lib::u16>(s[off]) |
                                 (static_cast<lib::u16>(s[off + 1]) << 8));
}

[[nodiscard]] constexpr lib::u32 rd_u32(lib::Span<const lib::u8> s, lib::u64 off) noexcept
{
    return static_cast<lib::u32>(rd_u16(s, off)) |
           (static_cast<lib::u32>(rd_u16(s, off + 2)) << 16);
}

[[nodiscard]] constexpr lib::u64 rd_u64(lib::Span<const lib::u8> s, lib::u64 off) noexcept
{
    return static_cast<lib::u64>(rd_u32(s, off)) |
           (static_cast<lib::u64>(rd_u32(s, off + 4)) << 32);
}

[[nodiscard]] constexpr bool fits(lib::Span<const lib::u8> s, lib::u64 off, lib::u64 n) noexcept
{
    return off <= s.size() && n <= s.size() && (off + n) <= s.size();
}

constexpr lib::Result<Elf_header, Elf_err> parse_elf_header_impl(lib::Span<const lib::u8> img) noexcept
{
    if (!fits(img, 0, Elf_ehdr_size)) {
        return lib::Result<Elf_header, Elf_err>{ lib::unexpected(Elf_err::Truncated) };
    }
    if (img[0] != 0x7F || img[1] != 'E' || img[2] != 'L' || img[3] != 'F') {
        return lib::Result<Elf_header, Elf_err>{ lib::unexpected(Elf_err::Bad_magic) };
    }
    if (img[4] != 2) { return lib::Result<Elf_header, Elf_err>{ lib::unexpected(Elf_err::Not_elf64) }; }
    if (img[5] != 1) { return lib::Result<Elf_header, Elf_err>{ lib::unexpected(Elf_err::Not_little) }; }
    if (rd_u16(img, 0x12) != Em_riscv) {
        return lib::Result<Elf_header, Elf_err>{ lib::unexpected(Elf_err::Bad_machine) };
    }

    Elf_header h{};
    h.entry     = rd_u64(img, 0x18);
    h.phoff     = rd_u64(img, 0x20);
    h.phentsize = rd_u16(img, 0x36);
    h.phnum     = rd_u16(img, 0x38);

    if (h.phnum == 0) { return lib::Result<Elf_header, Elf_err>{ lib::unexpected(Elf_err::No_load) }; }
    if (h.phentsize != Elf_phdr_size) {
        return lib::Result<Elf_header, Elf_err>{ lib::unexpected(Elf_err::Bad_phdr) };
    }
    /* 整张程序头表都必须在镜像内 */
    if (!fits(img, h.phoff, static_cast<lib::u64>(h.phnum) * Elf_phdr_size)) {
        return lib::Result<Elf_header, Elf_err>{ lib::unexpected(Elf_err::Bad_phdr) };
    }
    return lib::Result<Elf_header, Elf_err>{ h };
}

/* ★ `memsz < filesz` **只对 PT_LOAD 是错误**。
 *   实测踩到（t6，那份 busybox）：它的 `PT_RISCV_ATTRIBUTES`（type 0x70000003）是
 *   `filesz = 0x57 / memsz = 0` —— 非装载段的 `p_memsz` 不参与语义（Linux 只看
 *   PT_LOAD/PT_TLS 的它），对着它做一致性检查会让**整个映像**回 `Truncated`，
 *   而日志里只有一句 "ELF 装载失败 err=0"，完全看不出是这个原因。
 *   （主机侧复现脚本：用本仓的 `core_cpio.cpp` + `core_elf.cpp` 直接解析
 *     `build/initramfs.cpio` 里 `/bin/busybox` 的那一段 —— phdr[0] 就是它。） */
[[nodiscard]] constexpr bool memsz_filesz_ok(Elf_segment const& s) noexcept
{
    return !(s.type == Pt_load && s.memsz < s.filesz);
}
static_assert(memsz_filesz_ok(Elf_segment{ .type = Pt_load, .filesz = 0, .memsz = 0 }));
static_assert(memsz_filesz_ok(Elf_segment{ .type = 0x70000003u, .filesz = 0x57, .memsz = 0 }));
static_assert(!memsz_filesz_ok(Elf_segment{ .type = Pt_load, .filesz = 0x30, .memsz = 0x10 }));

constexpr lib::Result<Elf_segment, Elf_err>
parse_elf_phdr_impl(lib::Span<const lib::u8> img, Elf_header const& h, lib::usize index) noexcept
{
    if (index >= h.phnum) {
        return lib::Result<Elf_segment, Elf_err>{ lib::unexpected(Elf_err::Bad_phdr) };
    }
    const lib::u64 at = h.phoff + static_cast<lib::u64>(index) * Elf_phdr_size;

    Elf_segment s{};
    s.type   = rd_u32(img, at + 0x00);
    s.flags  = rd_u32(img, at + 0x04);
    s.offset = rd_u64(img, at + 0x08);
    s.vaddr  = rd_u64(img, at + 0x10);
    s.filesz = rd_u64(img, at + 0x20);
    s.memsz  = rd_u64(img, at + 0x28);

    if (!memsz_filesz_ok(s)) {
        return lib::Result<Elf_segment, Elf_err>{ lib::unexpected(Elf_err::Truncated) };
    }
    if (!fits(img, s.offset, s.filesz)) {
        return lib::Result<Elf_segment, Elf_err>{ lib::unexpected(Elf_err::Truncated) };
    }
    return lib::Result<Elf_segment, Elf_err>{ s };
}

} // namespace

lib::Result<Elf_header, Elf_err> parse_elf_header(lib::Span<const lib::u8> img) noexcept
{
    return parse_elf_header_impl(img);
}

lib::Result<Elf_segment, Elf_err>
parse_elf_phdr(lib::Span<const lib::u8> img, Elf_header const& h, lib::usize i) noexcept
{
    return parse_elf_phdr_impl(img, h, i);
}

/* ================= F2：纯粹性由 static_assert 证明 ================= */

namespace {

/* 造一个最小的"合法"ELF64 头（56 字节程序头表从 0x40 开始） */
constexpr lib::u8 k_min_elf[0x40 + 56] = {
    0x7F, 'E', 'L', 'F', 2, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0,   // e_ident
    0x02, 0x00,                                                  // e_type = ET_EXEC
    0xF3, 0x00,                                                  // e_machine = 243
    0x01, 0x00, 0x00, 0x00,                                      // e_version
    0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00,              // e_entry = 0x10000
    0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,              // e_phoff = 0x40
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,              // e_shoff
    0x00, 0x00, 0x00, 0x00,                                      // e_flags
    0x40, 0x00,                                                  // e_ehsize = 64
    0x38, 0x00,                                                  // e_phentsize = 56
    0x01, 0x00,                                                  // e_phnum = 1
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00,                          // shentsize/shnum/shstrndx
    // PT_LOAD
    0x01, 0x00, 0x00, 0x00,                                      // p_type = PT_LOAD
    0x05, 0x00, 0x00, 0x00,                                      // p_flags = R|X
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,              // p_offset = 0
    0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00,              // p_vaddr = 0x10000
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,              // p_paddr
    0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,              // p_filesz = 16
    0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,              // p_memsz = 32
    0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,              // p_align
};

template <typename T>
constexpr bool is_err(lib::Result<T, Elf_err> const& r, Elf_err e) noexcept
{
    return !r.has_value() && r.error() == e;
}

constexpr lib::Span<const lib::u8> whole() noexcept { return { k_min_elf, sizeof(k_min_elf) }; }

} // namespace

static_assert(parse_elf_header_impl(whole()).has_value(), "最小 ELF 头应当解析成功");
static_assert(parse_elf_header_impl(whole()).value().entry == 0x10000);
static_assert(parse_elf_header_impl(whole()).value().phnum == 1);
static_assert(parse_elf_header_impl(whole()).value().phentsize == 56);

/* 边界：**截断的镜像一律被拒**（外部输入不可信，S4.4） */
constexpr lib::u8 k_short[8] = { 0x7F, 'E', 'L', 'F', 2, 1, 1, 0 };
static_assert(is_err(parse_elf_header_impl({ k_short, sizeof(k_short) }), Elf_err::Truncated));

/* 边界：坏 magic / 非 64 位 / 非小端 / 非 RISC-V */
constexpr lib::u8 k_bad_magic[sizeof(k_min_elf)] = { 'X', 'E', 'L', 'F', 2, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
static_assert(is_err(parse_elf_header_impl({ k_bad_magic, sizeof(k_bad_magic) }), Elf_err::Bad_magic));

/* 段解析：PT_LOAD 的字段读对了 */
static_assert(parse_elf_phdr_impl(whole(), parse_elf_header_impl(whole()).value(), 0)
                  .value().vaddr == 0x10000);
static_assert(parse_elf_phdr_impl(whole(), parse_elf_header_impl(whole()).value(), 0)
                  .value().flags == (Pf_read | Pf_exec));
static_assert(parse_elf_phdr_impl(whole(), parse_elf_header_impl(whole()).value(), 0)
                  .value().memsz == 32);
/* 越界的下标必须被拒 */
static_assert(is_err(parse_elf_phdr_impl(whole(), parse_elf_header_impl(whole()).value(), 1),
                     Elf_err::Bad_phdr));

} // namespace kernel::vm
