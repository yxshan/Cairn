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
    lib::u64 image_base = 0;      // 首个 PT_LOAD 的 (vaddr - offset)
    bool have_base = false;

    for (lib::usize i = 0; i < h.value().phnum; ++i) {
        const auto ph = parse_elf_phdr(img, h.value(), i);
        if (!ph.has_value()) { return lib::Result<Loaded, Elf_err>{ lib::unexpected(ph.error()) }; }
        const auto s = ph.value();

        if (s.type != Pt_load || s.memsz == 0) { continue; }   // PT_GNU_STACK 等一律忽略
        any_load = true;

        /* ★ **先查回绕**（O4）：`vaddr + memsz` 一旦溢出，后面所有窗口检查都会
         *   被回绕后的值骗过去。镜像虽然来自构建期 initramfs，但解析器不该依赖这一点。 */
        if (s.memsz > (~lib::u64{ 0 }) - s.vaddr) {
            return lib::Result<Loaded, Elf_err>{ lib::unexpected(Elf_err::Out_of_window) };
        }
        const lib::u64 seg_end = s.vaddr + s.memsz - 1;      // 段末字节（含）
        const lib::u64 seg_page_end = align_up_page(s.vaddr + s.memsz);

        /* 段必须完整落在用户窗口内 —— 与 `map` 的正向检查同一条边界 */
        if (!in_user_window(s.vaddr) || !in_user_window(seg_end) || !in_user_window(seg_page_end - 1)) {
            return lib::Result<Loaded, Elf_err>{ lib::unexpected(Elf_err::Out_of_window) };
        }
        /* ★★ **镜像尺寸上限与用户栈窗口是两条独立的边界**（V14 重排的原因）。
         *    旧代码把两者混成一句：`align_up_page(end) > USER_STACK_BASE` —— 于是
         *    "镜像能多大"被"栈从哪开始"绑死（当时是 128 KiB）。现在：
         *      ① 尺寸：`> USER_IMAGE_MAX`（8 MiB）⇒ `Image_too_large`
         *      ② 压栈：`> USER_STACK_BASE` ⇒ `Image_overlaps_stack`
         *    两条都会让 `execve` 失败，所以**必须能区分**（否则日志里只有一个 err 数字）。 */
        if (seg_page_end > USER_IMAGE_MAX) {
            return lib::Result<Loaded, Elf_err>{ lib::unexpected(Elf_err::Image_too_large) };
        }
        if (seg_page_end > USER_STACK_BASE) {
            return lib::Result<Loaded, Elf_err>{ lib::unexpected(Elf_err::Image_overlaps_stack) };
        }
        /* ★ **ELF 的页同余式**：`p_vaddr ≡ p_offset (mod PAGE_SIZE)`。
         *   不成立时按页装载会把段内容搬到错误的偏移上 —— 而**不是**报错，
         *   于是症状是"程序里某些常量是垃圾"。这里明确回 `Bad_align`。
         *   （实测本二进制：`p_vaddr = 0x10'02e8`、`p_offset = 0xf'02e8`，同余 0x2e8 ✓，
         *     且它**不是**页对齐的 —— 这正是旧装法在 `map` 上撞 `Misaligned` 的原因。） */
        if (((s.vaddr ^ s.offset) & (PAGE_SIZE - 1)) != 0) {
            return lib::Result<Loaded, Elf_err>{ lib::unexpected(Elf_err::Bad_align) };
        }
        if (s.filesz > s.memsz) {
            return lib::Result<Loaded, Elf_err>{ lib::unexpected(Elf_err::Truncated) };
        }
        /* 段按**页区间**递增且不得重叠 —— 否则后一个会覆盖前一个的映射。
         * 判据用**取整后的页界**：两个段真的共享一页时明确回 `Overlap`，
         * 而不是让它落到 `map` 的 `Already_mapped` 上（那样日志里看不出原因）。 */
        const lib::u64 seg_page_begin = align_down_page(s.vaddr);
        if (seg_page_begin < prev_end) {
            return lib::Result<Loaded, Elf_err>{ lib::unexpected(Elf_err::Overlap) };
        }
        prev_end = seg_page_end;
        if (out.end < prev_end) { out.end = prev_end; }
        if (!have_base) { image_base = s.vaddr - s.offset; have_base = true; }

        /* W^X 不做强制（ADR-0006/01-vm 列为 v1 不做），但权限照 ELF 的 p_flags 走 */
        const Map_flags mf{ true, (s.flags & Pf_write) != 0, (s.flags & Pf_exec) != 0, true };

        /* ★★ **按页装载，且以页对齐的 VA 调 `map`**（P0-1 的第二处必改点）。
         *   旧循环以 `s.vaddr + off` 调 `map`，而 `p_vaddr` **不必**页对齐（实测那份
         *   busybox 的 RW 段就是 `0x10'02e8`）⇒ `map` 回 `Misaligned` ⇒ 装载失败。
         *   新循环对每一页取"段 ∩ 页"的区间，把那段字节拷进页内对应偏移，
         *   页头/页尾落在段外的部分保持 0（ELF 语义就是如此）。 */
        for (lib::u64 page = seg_page_begin; page < seg_page_end; page += PAGE_SIZE) {
            const auto frame = alloc_frame();
            if (!frame.has_value()) {
                return lib::Result<Loaded, Elf_err>{ lib::unexpected(Elf_err::No_frame) };
            }

            /* 先整页清零 —— `.bss` 的尾巴（memsz > filesz 的那部分）就得靠这一步 */
            arch::zero_page_pa(frame.value().raw);

            const lib::u64 lo = (page > s.vaddr) ? page : s.vaddr;
            const lib::u64 hi = (page + PAGE_SIZE < s.vaddr + s.memsz)
                                ? (page + PAGE_SIZE) : (s.vaddr + s.memsz);
            if (hi > lo) {
                const lib::u64 seg_off = lo - s.vaddr;             // 段内偏移
                const lib::u64 in_file = (seg_off < s.filesz) ? (s.filesz - seg_off) : 0;
                const lib::u64 want    = hi - lo;
                const lib::u64 n       = (want < in_file) ? want : in_file;
                if (n > 0) {
                    arch::copy_to_pa(frame.value().raw + (lo - page),
                                     img.data() + s.offset + seg_off, n);
                }
            }

            const auto m = map(as, page, frame.value(), mf);
            if (!m.has_value()) {
                free_frame(frame.value());
                return lib::Result<Loaded, Elf_err>{ lib::unexpected(Elf_err::Map_failed) };
            }
        }
    }

    if (!any_load) { return lib::Result<Loaded, Elf_err>{ lib::unexpected(Elf_err::No_load) }; }
    /* ★ P0-2：`auxv` 的 `AT_PHDR/AT_PHNUM/AT_PHENT`（glibc 静态起动必需） */
    out.phdr  = image_base + h.value().phoff;
    out.phnum = h.value().phnum;
    out.phent = h.value().phentsize;
    return lib::Result<Loaded, Elf_err>{ out };
}

} // namespace kernel::vm
