#ifndef KERNEL_LIB_CONSOLE_HPP
#define KERNEL_LIB_CONSOLE_HPP

/* lib：格式化输出与 panic 的**副作用外壳**（S4.7 F1）。
 *
 * 依赖方向问题与它的解法：
 *   S3.1 把 `kprintf` 与 `panic` 归 `lib`；S3.2 规定 **`lib` 不依赖任何模块**；
 *   而 S3.1 把"控制台输出"归 `arch`。⇒ `lib` 需要输出目标，却不能依赖 `arch`。
 *
 *   解法用的是**既有条款**：S4.7 F4 明文允许"模块的可变状态必须是单一命名的所有者，
 *   且只能经该模块接口访问"，S4.1 要求它标 `constinit`。
 *   ⇒ sink 由 `lib` 持有（`constinit` 单一名所有者），由 `syscall` 在引导时安装。
 *      方向是 `syscall → lib` 与 `arch → lib`，都合法。
 *
 * 已知边界：**sink 安装之前，本文件的输出是静默的**。
 *   引导蹦床不用这里（它有自己的汇编 panic 路径），所以实际不会走到。*/

#include <kernel/lib/core_span.hpp>
#include <kernel/lib/types.hpp>

namespace kernel::lib {

/* 安装副作用。由组合根（`syscall`）在引导最早期调用，只调用一次。 */
void set_console_sink(void (*sink)(char)) noexcept;
void set_halt_sink(void (*sink)()) noexcept;

/* 逐字符输出。sink 未安装则静默丢弃。 */
void putc(char c) noexcept;

/* 以 NUL 结尾的字符串。 */
void puts(const char* s) noexcept;

/* 格式化输出。支持的转换（**v1 不支持宽度/精度修饰符**，调用方须传完整宽度的类型）：
 *   %s → const char*      %d → long(i64)        %u → unsigned long(u64)
 *   %x → unsigned long    %% → '%'
 * 未知转换按字面输出（`%q` 打出 `%q`），不 panic。
 *
 * ⚠️ **没有 `%p`**（M0-5 移除）。理由：C++ 里把指针转成整数必须用 `reinterpret_cast`，
 *    而 **ADR-0015 §1.5 把 `reinterpret_cast` 限死在 `src/arch/`**；
 *    `tools/gates.py` 的 C4 检查会把它抓出来（第一次就是在这个函数的 `%p` 分支上抓到的）。
 *    ⇒ **打印地址一律写 `0x%x` 并传 `lib::u64`。** */
void kprintf(const char* fmt, ...) noexcept;

/* 内部不变式被破坏时的终止路径（S4.5）。不返回。 */
[[noreturn]] void panic(const char* msg) noexcept;

} // namespace kernel::lib

#endif
