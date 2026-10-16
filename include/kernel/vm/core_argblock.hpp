#ifndef KERNEL_VM_CORE_ARGBLOCK_HPP
#define KERNEL_VM_CORE_ARGBLOCK_HPP

/**
 * @brief vm 纯核心：进程入口栈上参数区里的 `auxv`（辅助向量，参见 P0-2）。
 *
 * @resp    按固定顺序算出一张 `auxv` 表：把 `AT_*` 键与调用方给的值配对，
 *          并以 `AT_NULL` 结束。
 * @nonresp 不碰内存、不调 `arch::`、不决定把表摆在哪：往用户栈上摆表是副作用外壳
 *          （`src/syscall/syscall.cpp` 的 `push_arg_block`）的事。也不参与任何内核判定：
 *          这些键只是 libc 起动的输入。
 * @onfail  表容量固定：算出来的项数不会超过 `Max_auxv`，因此没有失败返回。
 *
 * @note 为什么这是硬前置（不是"锦上添花"）：libc 起动时必读 `auxv`。
 *       musl（静态）要 `AT_PAGESZ`（即 `libc.page_size`；缺了它 malloc 与 `sysconf`
 *       的页取整全错）、`AT_RANDOM`（stack canary 的 `__init_ssp`）、
 *       `AT_UID`/`AT_EUID`/`AT_GID`/`AT_EGID`、`AT_SECURE`、`AT_EXECFN`；
 *       glibc（静态）要上面全部，再加 `AT_PHDR`/`AT_PHNUM`/`AT_PHENT`
 *       （`_dl_aux_init` 要用它来定位 TLS，即 `PT_TLS`）。
 *       早期实现按 psABI 摆了 `argc`/`argv`/`envp` 就停在 envp 的 NULL，后面什么都没有。
 */

#include <kernel/lib/types.hpp>

namespace kernel::vm {

/** @brief Linux/asm-generic 的 `auxv` 键（`uapi/linux/auxvec.h`）。 */
inline constexpr lib::u64 AT_NULL   = 0;    // 结束
inline constexpr lib::u64 AT_PHDR   = 3;    // 程序头表在用户空间里的 VA
inline constexpr lib::u64 AT_PHENT  = 4;
inline constexpr lib::u64 AT_PHNUM  = 5;
inline constexpr lib::u64 AT_PAGESZ = 6;
inline constexpr lib::u64 AT_BASE   = 7;    // 解释器基址：静态链接 ⇒ 0
inline constexpr lib::u64 AT_ENTRY  = 9;
inline constexpr lib::u64 AT_UID    = 11;
inline constexpr lib::u64 AT_EUID   = 12;
inline constexpr lib::u64 AT_GID    = 13;
inline constexpr lib::u64 AT_EGID   = 14;
inline constexpr lib::u64 AT_HWCAP  = 16;   // **保守**：不声称任何扩展
inline constexpr lib::u64 AT_CLKTCK = 17;
inline constexpr lib::u64 AT_SECURE = 23;   // 0 = 非 setuid 路径
inline constexpr lib::u64 AT_RANDOM = 25;   // 指向 16 字节
inline constexpr lib::u64 AT_EXECFN = 31;   // 可执行文件路径（这里是 `argv[0]`）

inline constexpr lib::usize Max_auxv = 24;   // 一条 `AT_NULL` 也占一格

/**
 * @brief `auxv` 里的一对（键, 值）。
 */
struct Auxv_pair {
    lib::u64 key = 0;    // F14
    lib::u64 val = 0;
};

/**
 * @brief 一张算好的 `auxv` 表。
 * @invariant `count` 不超过 `Max_auxv`，且最后一项的键是 `AT_NULL`。
 */
struct Auxv_table {
    Auxv_pair item[Max_auxv]{};   // F14
    lib::usize count = 0;
};

/** @brief 纯输入（全部由调用方从 `Loaded` / 用户栈上已摆好的东西取来）。 */
/**
 * @brief 摆 `auxv` 用的全部输入值。
 */
struct Auxv_inputs {
    lib::u64 phdr      = 0;    // F14：`Loaded.phdr`
    lib::u64 phent     = 0;
    lib::u64 phnum     = 0;
    lib::u64 entry     = 0;    // F14：`Loaded.entry`
    lib::u64 random_va = 0;    // F14：已摆在用户栈上的 16 字节区
    lib::u64 execfn_va = 0;    // F14：`argv[0]` 字符串的 VA
    lib::u64 pagesz    = 4096; // F14
    lib::u64 clktck    = 100;  // F14
};

/** @brief 按固定顺序摆出 `auxv`："合成视图"的键（uid 系/secure/hwcap）恒为常量，
 * 与 §9 D3 的裁决同源 —— 它们不参与任何内核判定，只是 libc 起动的输入。 */
[[nodiscard]] Auxv_table build_auxv(Auxv_inputs const& in) noexcept;

} // namespace kernel::vm

#endif
