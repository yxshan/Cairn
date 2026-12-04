#ifndef KERNEL_VM_ELF_HPP
#define KERNEL_VM_ELF_HPP

/**
 * @brief vm：ELF64 装载（参见 V10）。
 *
 * @resp    解析 ELF 头与程序头（纯核心，全部带边界检查），以及把 `PT_LOAD` 段
 *          分配帧、复制、映射进地址空间（副作用外壳）。
 * @nonresp 不做重定位、不做动态链接、不做 `PT_INTERP`、不做 PIE：v1 只装静态链接的
 *          可执行文件，所以解释器与符号解析都不在本模块职责内。
 * @onfail  失败返回 `Elf_err`；映射失败时调用方必须回收已经装好的那部分空间。
 *
 * @note 分两层：纯核心（`core_elf.cpp`：解析头与程序头）与副作用外壳
 *       （`elf.cpp`：分配帧、复制、映射）。这样解析逻辑可以脱离内存环境被证明与测试。
 * @note v1 只支持：64 位 ELF、小端、机器为 RISC-V、可执行类型 `ET_EXEC`。
 */

#include <kernel/lib/core_result.hpp>
#include <kernel/lib/core_span.hpp>
#include <kernel/lib/types.hpp>
#include <kernel/vm/address_space.hpp>

namespace kernel::vm {

/**
 * @brief ELF 装载的失败原因。
 * @note 镜像"压到栈"与"太大"分开两类：前者是布局冲突（改栈基址能解），
 *       后者是绝对上限（改布局解不了），回同一类会掩盖真实原因。
 */
enum class Elf_err : lib::u8 {
    Truncated,        // 镜像比头里声明的短
    Bad_magic,        // 不是 \x7fELF
    Not_elf64,        // 不是 64 位
    Not_little,       // 不是小端
    Bad_machine,      // 不是 EM_RISCV(243)
    Bad_type,         // e_type 不是 ET_EXEC（v1 没有动态链接与重定位）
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

/* 解析只读内存、不改状态，所以可以脱离帧分配被单独证明。 */


inline constexpr lib::u16 Em_riscv  = 243;
inline constexpr lib::u32 Pt_load   = 1;
inline constexpr lib::u32 Pf_exec   = 0x1;
inline constexpr lib::u32 Pf_write  = 0x2;
inline constexpr lib::u32 Pf_read   = 0x4;

inline constexpr lib::u64 Elf_ehdr_size = 64;
inline constexpr lib::u64 Elf_phdr_size = 56;

/**
 * @brief 从 ELF 头里取出、且装载真正会用到的字段。
 */
struct Elf_header {
    lib::u64 entry     = 0;   // F14
    lib::u64 phoff     = 0;
    lib::u16 phentsize = 0;
    lib::u16 phnum     = 0;
};

/**
 * @brief 一个程序头（`PT_LOAD` 段）的字段。
 */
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

/**
 * @brief 一次成功装载的结果。
 * @invariant `end` 是装载后的最高地址向上取整到页：它是 `brk` 起点的参考。
 */
struct Loaded {
    lib::u64 entry = 0;       // F14
    lib::u64 end   = 0;       // 装载后的最高地址（向上取整到页；供 `brk` 起点参考）

    //  `auxv` 需要的三项（libc 起动读它；glibc 静态必需 `AT_PHDR`；参见 P0-2）。
    // `phdr` 是用户地址空间里程序头表的 VA：
    // 取首个 `PT_LOAD` 的 `vaddr - offset`（即映像的装入基址）再加 `e_phoff`。
    // 实测本仓库那份 busybox：基址 `0x1'0000`、`e_phoff = 64`，于是 `AT_PHDR = 0x1'0040`。
    lib::u64 phdr  = 0;       // F14
    lib::u64 phnum = 0;       // F14
    lib::u64 phent = 0;       // F14（`e_phentsize`）
};

/** @brief 把 `img` 里的 PT_LOAD 段装进 `as`。会分配帧并映射（U=1）。 */
[[nodiscard]] lib::Result<Loaded, Elf_err>
load_elf(Address_space& as, lib::Span<const lib::u8> img) noexcept;

} // namespace kernel::vm

#endif
