#ifndef KERNEL_VM_ELF_HPP
#define KERNEL_VM_ELF_HPP

/* vm：ELF64 装载（V10）。
 *
 * 分成**纯核心**（`core_elf.cpp`：解析头与程序头，全部带边界检查）与
 * **副作用外壳**（`elf.cpp`：分配帧、复制、映射）。
 *
 * v1 只支持：ELF64、小端、EM_RISCV、`ET_EXEC`（**不做重定位**、不做动态链接）。
 * 不做 `PT_INTERP`、不做 PIE —— 静态链接的可执行文件。*/

#include <kernel/lib/core_result.hpp>
#include <kernel/lib/core_span.hpp>
#include <kernel/lib/types.hpp>
#include <kernel/vm/address_space.hpp>

namespace kernel::vm {

enum class Elf_err : lib::u8 {
    Truncated,        // 镜像比头里声明的短
    Bad_magic,        // 不是 \x7fELF
    Not_elf64,        // 不是 64 位
    Not_little,       // 不是小端
    Bad_machine,      // 不是 EM_RISCV(243)
    Bad_phdr,         // 程序头表越界 / e_phentsize 不对
    No_load,          // 一个 PT_LOAD 都没有
    Out_of_window,    // 段的 vaddr 落在用户窗口之外
    Overlap,          // 段与段重叠
    Bad_align,        // vaddr 与 offset 的页内偏移不一致
    Image_overlaps_stack,   // ★ 镜像末端会压到用户栈窗口（`>= USER_STACK_BASE`）
    Image_too_large,        // ★ 镜像超过 `USER_IMAGE_MAX`（与栈基址**解耦**的那个上限）
    No_frame,
    Map_failed,
};

/* --- 纯核心（`src/vm/core_elf.cpp`）--- */

inline constexpr lib::u16 Em_riscv  = 243;
inline constexpr lib::u32 Pt_load   = 1;
inline constexpr lib::u32 Pf_exec   = 0x1;
inline constexpr lib::u32 Pf_write  = 0x2;
inline constexpr lib::u32 Pf_read   = 0x4;

inline constexpr lib::u64 Elf_ehdr_size = 64;
inline constexpr lib::u64 Elf_phdr_size = 56;

struct Elf_header {
    lib::u64 entry     = 0;   // F14
    lib::u64 phoff     = 0;
    lib::u16 phentsize = 0;
    lib::u16 phnum     = 0;
};

struct Elf_segment {
    lib::u32 type   = 0;      // F14（装载器只看 `Pt_load`）
    lib::u64 vaddr  = 0;
    lib::u64 offset = 0;
    lib::u64 filesz = 0;
    lib::u64 memsz  = 0;
    lib::u32 flags  = 0;
};

[[nodiscard]] lib::Result<Elf_header, Elf_err>
parse_elf_header(lib::Span<const lib::u8> img) noexcept;

[[nodiscard]] lib::Result<Elf_segment, Elf_err>
parse_elf_phdr(lib::Span<const lib::u8> img, Elf_header const& h, lib::usize index) noexcept;

/* --- 副作用外壳（`src/vm/elf.cpp`）--- */

struct Loaded {
    lib::u64 entry = 0;       // F14
    lib::u64 end   = 0;       // 装载后的最高地址（向上取整到页；供 `brk` 起点参考）

    /* ★ P0-2：`auxv` 需要的三项（libc 起动读它；glibc 静态**必需** `AT_PHDR`）。
     * `phdr` 是**用户地址空间里**程序头表的 VA：
     * 取首个 `PT_LOAD` 的 `vaddr - offset`（= 映像的装入基址）再加 `e_phoff`。
     * 实测本仓库那份 busybox：基址 `0x1'0000`、`e_phoff = 64` ⇒ `AT_PHDR = 0x1'0040`。 */
    lib::u64 phdr  = 0;       // F14
    lib::u64 phnum = 0;       // F14
    lib::u64 phent = 0;       // F14（`e_phentsize`）
};

/* 把 `img` 里的 PT_LOAD 段装进 `as`。**会分配帧并映射**（U=1）。 */
[[nodiscard]] lib::Result<Loaded, Elf_err>
load_elf(Address_space& as, lib::Span<const lib::u8> img) noexcept;

} // namespace kernel::vm

#endif
