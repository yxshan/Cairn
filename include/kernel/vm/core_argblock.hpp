#ifndef KERNEL_VM_CORE_ARGBLOCK_HPP
#define KERNEL_VM_CORE_ARGBLOCK_HPP

/* vm 纯核心：进程**入口栈上那块参数区**里的 `auxv`（P0-2）。
 *
 * 为什么这是硬前置（不是"锦上添花"）：libc 起动时**必读** `auxv`。
 *   · musl（静态）：`AT_PAGESZ` ⇒ `libc.page_size`（缺了它 malloc/`sysconf` 的页取整全错）、
 *     `AT_RANDOM`（stack canary 的 `__init_ssp`）、`AT_UID/EUID/GID/EGID`、`AT_SECURE`、`AT_EXECFN`；
 *   · glibc（静态）：上面全部 + `AT_PHDR`/`AT_PHNUM`/`AT_PHENT`（`_dl_aux_init` ⇒ TLS/`PT_TLS`）。
 * 旧实现按 psABI 摆了 `argc/argv/envp` 就**停在 envp 的 NULL** —— 后面什么都没有。
 *
 * 本模块只算**那张表**（纯核心：不碰内存、不调 `arch::`）；把表摆到用户栈上是
 * 副作用外壳（`src/syscall/syscall.cpp` 的 `push_arg_block`）的事。 */

#include <kernel/lib/types.hpp>

namespace kernel::vm {

/* Linux/asm-generic 的 `auxv` 键（`uapi/linux/auxvec.h`）。 */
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

struct Auxv_pair {
    lib::u64 key = 0;    // F14
    lib::u64 val = 0;
};

struct Auxv_table {
    Auxv_pair item[Max_auxv]{};   // F14
    lib::usize count = 0;
};

/* 纯输入（全部由调用方从 `Loaded` / 用户栈上已摆好的东西取来）。 */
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

/* 按**固定顺序**摆出 `auxv`："合成视图"的键（uid 系/secure/hwcap）恒为常量，
 * 与 §9 D3 的裁决同源 —— 它们**不参与任何内核判定**，只是 libc 起动的输入。 */
[[nodiscard]] Auxv_table build_auxv(Auxv_inputs const& in) noexcept;

} // namespace kernel::vm

#endif
