#ifndef KERNEL_LIB_CORE_MEM_HPP
#define KERNEL_LIB_CORE_MEM_HPP

/* lib：内存原语（S4.1 的"必须自行提供"）。
 *
 * 分工：
 *   **纯核心**（本头文件 + `src/lib/core_mem.cpp`）—— 按 `Span` 表达，`constexpr`，
 *   由 `static_assert` 证明（F2）。
 *   **C ABI 垫片**（`extern "C" memset/memcpy/...`）—— 因为**编译器生成的调用用的是 C 名字**
 *   （零初始化一个大对象就会生成 `memset`）。垫片也是纯转发，**不用 `reinterpret_cast`**
 *   （`void*` → `u8*` 是 `static_cast`，ADR-0015 的禁令不适用）。
 *
 * 头文件而非 src/：非模板，本可以让调用方看到声明即可；
 * 但 `Span` 参数需要完整类型，故仍放在 `include/`。*/

#include <kernel/lib/core_span.hpp>
#include <kernel/lib/types.hpp>

namespace kernel::lib {

/* 把 dst 的每个字节写成 value。 */
void fill(Span<u8> dst, u8 value) noexcept;

/* 按字节复制。**要求不重叠**——重叠请用 move。 */
void copy(Span<u8> dst, Span<const u8> src) noexcept;

/* 处理重叠的复制（等价于 memmove 的语义）。 */
void move(Span<u8> dst, Span<const u8> src) noexcept;

/* 字典序比较：a<b 返回负，相等返回 0，a>b 返回正。 */
[[nodiscard]] i32 compare(Span<const u8> a, Span<const u8> b) noexcept;

} // namespace kernel::lib

/* 编译器生成调用时用的 C 名字。 */
extern "C" {
void* memset(void* dst, int c, unsigned long n) noexcept;
void* memcpy(void* dst, const void* src, unsigned long n) noexcept;
void* memmove(void* dst, const void* src, unsigned long n) noexcept;
int   memcmp(const void* a, const void* b, unsigned long n) noexcept;
}

#endif
