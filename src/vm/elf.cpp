#include <kernel/arch/mem.hpp>
#include <kernel/vm/elf.hpp>

/* vm 的副作用外壳：把 ELF 的 PT_LOAD 段装进地址空间。*/

namespace kernel::vm {

lib::Result<Loaded, Elf_err> load_elf(Address_space& as, lib::Span<const lib::u8> img) noexcept
{
    const auto h = parse_elf_header(img);
    if (!h.has_value()) { return lib::Result<Loaded, Elf_err>{ lib::unexpected(h.error()) }; }

    Loaded out{};
    out.entry = h.value().entry;

    lib::u64 prev_end = 0;
    bool any_load = false;

    for (lib::usize i = 0; i < h.value().phnum; ++i) {
        const auto ph = parse_elf_phdr(img, h.value(), i);
        if (!ph.has_value()) { return lib::Result<Loaded, Elf_err>{ lib::unexpected(ph.error()) }; }
        const auto s = ph.value();

        if (s.type != Pt_load || s.memsz == 0) { continue; }   // PT_GNU_STACK 等一律忽略
        any_load = true;

        /* 段必须完整落在用户窗口内 —— 与 `map` 的正向检查同一条边界 */
        if (!in_user_window(s.vaddr) || !in_user_window(s.vaddr + s.memsz - 1)) {
            return lib::Result<Loaded, Elf_err>{ lib::unexpected(Elf_err::Out_of_window) };
        }
        /* 段按 vaddr 递增，且**不得重叠** —— 否则后一个会覆盖前一个的映射 */
        if (s.vaddr < prev_end) {
            return lib::Result<Loaded, Elf_err>{ lib::unexpected(Elf_err::Overlap) };
        }
        prev_end = s.vaddr + s.memsz;
        if (out.end < prev_end) { out.end = prev_end; }

        /* W^X 不做强制（ADR-0006/01-vm 列为 v1 不做），但权限照 ELF 的 p_flags 走 */
        const Map_flags mf{ true, (s.flags & Pf_write) != 0, (s.flags & Pf_exec) != 0, true };

        for (lib::u64 off = 0; off < s.memsz; off += PAGE_SIZE) {
            const auto frame = alloc_frame();
            if (!frame.has_value()) {
                return lib::Result<Loaded, Elf_err>{ lib::unexpected(Elf_err::No_frame) };
            }

            /* 先整页清零 —— `.bss` 的尾巴（memsz > filesz 的那部分）就得靠这一步 */
            arch::zero_page_pa(frame.value().raw);
            if (off < s.filesz) {
                const lib::u64 n = (s.filesz - off < PAGE_SIZE) ? (s.filesz - off) : PAGE_SIZE;
                arch::copy_to_pa(frame.value().raw, img.data() + s.offset + off, n);
            }

            const auto m = map(as, s.vaddr + off, frame.value(), mf);
            if (!m.has_value()) {
                free_frame(frame.value());
                return lib::Result<Loaded, Elf_err>{ lib::unexpected(Elf_err::Map_failed) };
            }
        }
    }

    if (!any_load) { return lib::Result<Loaded, Elf_err>{ lib::unexpected(Elf_err::No_load) }; }
    return lib::Result<Loaded, Elf_err>{ out };
}

} // namespace kernel::vm
