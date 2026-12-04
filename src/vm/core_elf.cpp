#include <kernel/vm/elf.hpp>

/**
 * @brief vm 的纯核心：ELF64 的头与程序头的解析（参见 elf.hpp 的 Elf_err::Not_elf64）。
 *
 * @resp   把一段字节流按 ELF 的固定布局解出头字段与某个程序头字段，
 *         并在每一步做边界检查（头里的数字是外部输入，一个都不能信，参见 S4.4）。
 * @nonresp 不分配帧、不映射、不复制段内容（那是 elf.cpp 的副作用外壳）；
 *         也不做重定位、不做动态链接 —— v1 只认静态链接的 ET_EXEC。
 * @onfail 一切异常输入都翻译成 Elf_err 返回，不 panic、不越界读；
 *         判别不了的一律归到 Truncated（宁可拒装，不可按错的字段装）。
 *
 * @note 纯核心的纪律（F1，参见 tools/gates.py）：不出现 volatile、内联汇编、分配，
 *       也不调用 arch:: / dev:: —— 因此下面的 static_assert 能在宿主编译器上求值。
 */
namespace kernel::vm {

namespace {

//  逐字节拼出整数，而不是把字节流 cast 成结构体：
// · 镜像在内存里可以是任意对齐的，结构体 cast 会引入未对齐访问；
// · cast 这条路只允许出现在 arch（参见 ADR-0015 §1.5）；
// · 显式移位把"小端"这件事写在脸上，读者不必去查主机字节序。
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

//  [off, off+n) 是否整段落在镜像内。
// 三条判据的顺序有讲究：先各判 off 与 n 本身，最后才判 off + n ——
// 这样即使 off + n 回绕（恶意头可以让它绕回来），前两条也已经先把它挡住。
[[nodiscard]] constexpr bool fits(lib::Span<const lib::u8> s, lib::u64 off, lib::u64 n) noexcept
{
    return off <= s.size() && n <= s.size() && (off + n) <= s.size();
}

constexpr lib::Result<Elf_header, Elf_err> parse_elf_header_impl(lib::Span<const lib::u8> img) noexcept
{
    /* 先判长度再碰字节：下面每一条都要读 img[i]，越界读是 UB 而不是错误码。 */
    if (!fits(img, 0, Elf_ehdr_size)) {
        return lib::Result<Elf_header, Elf_err>{ lib::unexpected(Elf_err::Truncated) };
    }
    if (img[0] != 0x7F || img[1] != 'E' || img[2] != 'L' || img[3] != 'F') {
        return lib::Result<Elf_header, Elf_err>{ lib::unexpected(Elf_err::Bad_magic) };
    }
    /* e_ident[4] = EI_CLASS：2 = 64 位。v1 只实现 64 位布局。 */
    if (img[4] != 2) { return lib::Result<Elf_header, Elf_err>{ lib::unexpected(Elf_err::Not_elf64) }; }
    /* e_ident[5] = EI_DATA：1 = 小端。读字段的移位顺序就是按小端写死的。 */
    if (img[5] != 1) { return lib::Result<Elf_header, Elf_err>{ lib::unexpected(Elf_err::Not_little) }; }
    /* e_machine == 243（EM_RISCV）：别的机器码我们既不会装载也不会执行。 */
    if (rd_u16(img, 0x12) != Em_riscv) {
        return lib::Result<Elf_header, Elf_err>{ lib::unexpected(Elf_err::Bad_machine) };
    }
    // e_type 必须是 ET_EXEC(2)：v1 无动态链接与重定位，别的类型装起来也跑不对。
    if (rd_u16(img, 0x10) != 2) { return lib::Result<Elf_header, Elf_err>{ lib::unexpected(Elf_err::Bad_type) }; }

    Elf_header h{};
    h.entry     = rd_u64(img, 0x18);
    h.phoff     = rd_u64(img, 0x20);
    h.phentsize = rd_u16(img, 0x36);
    h.phnum     = rd_u16(img, 0x38);

    //  一个程序头都没有，则没有可装载的段，装载器无事可做（明确回 No_load，
    // 而不是让它落到后面"循环了 0 次"的路径上）。
    if (h.phnum == 0) { return lib::Result<Elf_header, Elf_err>{ lib::unexpected(Elf_err::No_load) }; }
    /* 布局写死 56 字节；别的尺寸读出来的字段位置就是错的，只能拒。 */
    if (h.phentsize != Elf_phdr_size) {
        return lib::Result<Elf_header, Elf_err>{ lib::unexpected(Elf_err::Bad_phdr) };
    }
    //  整张程序头表都必须在镜像内。phnum 是 16 位，乘 56 不会溢出。
    // 这里一次性判掉，后面 parse_elf_phdr 就能只依赖"index < phnum"这一条。
    if (!fits(img, h.phoff, static_cast<lib::u64>(h.phnum) * Elf_phdr_size)) {
        return lib::Result<Elf_header, Elf_err>{ lib::unexpected(Elf_err::Bad_phdr) };
    }
    return lib::Result<Elf_header, Elf_err>{ h };
}

//  memsz < filesz 只对 PT_LOAD 是错误。
// 实测踩到（t6 那一轮，那份 busybox；参见 docs/v1/子代理-v14-实现说明.md 的 §8①）：
// 它的 PT_RISCV_ATTRIBUTES（type 0x70000003）是 filesz = 0x57 / memsz = 0 ——
// 非装载段的 p_memsz 不参与语义（Linux 只看 PT_LOAD/PT_TLS 的它），
// 对着它做一致性检查会让整个映像回 Truncated，而日志里只有一句
// "ELF 装载失败 err=0"，完全看不出是这个原因。
// （主机侧复现脚本：用本仓的 core_cpio.cpp + core_elf.cpp 直接解析
// build/initramfs.cpio 里 /bin/busybox 的那一段 —— phdr[0] 就是它。）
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
    //  index 越界会让下面的 at 落到程序头表之外：先判它，后面的读才安全
    // （表本身已在 parse_elf_header 里证明整段在镜像内）。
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
    //  段内容必须整段在镜像里：s.offset 与 s.filesz 都是头里的数，
    // 不判的话加载期会拿越界的源指针去 copy。
    if (!fits(img, s.offset, s.filesz)) {
        return lib::Result<Elf_segment, Elf_err>{ lib::unexpected(Elf_err::Truncated) };
    }
    return lib::Result<Elf_segment, Elf_err>{ s };
}

} // namespace

/**
 * @brief 解析 ELF 头。
 *
 * @param[in] img 整个镜像的字节流。
 * @return 成功时给出 entry / phoff / phentsize / phnum（只保留装载用得上的字段）；
 *         失败时给出具体的 Elf_err（Truncated / Bad_magic / Not_elf64 /
 *         Not_little / Bad_machine / No_load / Bad_phdr）。
 *
 * @pre img 是调用方可读的内存，大小就是镜像大小（本函数只按 size 判界，不信任内容）。
 * @post 成功返回时，整张程序头表已证明落在 img 内 —— parse_elf_phdr 可以放心用它。
 * @post 失败返回时没有任何副作用（纯函数，不动任何状态）。
 */
lib::Result<Elf_header, Elf_err> parse_elf_header(lib::Span<const lib::u8> img) noexcept
{
    return parse_elf_header_impl(img);
}

/**
 * @brief 解析第 index 个程序头。
 *
 * @param[in] img   整个镜像的字节流。
 * @param[in] h     已由 parse_elf_header 成功解析出的头。
 * @param[in] index 程序头的下标，从 0 开始。
 * @return 成功时给出该段的 type/flags/offset/vaddr/filesz/memsz；
 *         下标越界或尺寸不自洽时返回 Bad_phdr / Truncated。
 *
 * @pre h 必须来自同一个 img 的成功解析结果（本函数信任 h，不重复校验表的位置）。
 * @pre index < h.phnum；越界在这里被拒，而不是让调用方自己判。
 * @post 成功返回时该段的文件内容 [offset, offset+filesz) 已证明落在 img 内。
 */
lib::Result<Elf_segment, Elf_err>
parse_elf_phdr(lib::Span<const lib::u8> img, Elf_header const& h, lib::usize i) noexcept
{
    return parse_elf_phdr_impl(img, h, i);
}

/* ================= F2（参见 tools/gates.py）：纯粹性由 static_assert 证明 ================= */

namespace {

/* 造一个最小的"合法"ELF 头（56 字节程序头表从 0x40 开始） */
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

/* 边界：截断的镜像一律被拒（外部输入不可信，参见 S4.4） */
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
