#ifndef KERNEL_VM_CORE_VADDR_HPP
#define KERNEL_VM_CORE_VADDR_HPP

/* vm：虚拟地址的分解与合成（纯核心）。
 *
 * 定义在 `src/vm/core_vaddr.cpp`（F1）。
 * 本接口的形状来自标准**自己的样例**附录 E.1 —— 逐字实现，以便标准与代码互为对照。
 *
 * 与 `arch` 的分工（S3.1）：`vm` 做地址算术；PTE 的位域在 `arch`。*/

#include <kernel/lib/core_optional.hpp>
#include <kernel/lib/types.hpp>

namespace kernel::vm {

/* Sv39：39 位 VA = 9 + 9 + 9 位页号 + 12 位页内偏移。 */
struct Vaddr {
    lib::u16 vpn2   = 0;   // F14
    lib::u16 vpn1   = 0;
    lib::u16 vpn0   = 0;
    lib::u16 offset = 0;
};

[[nodiscard]] Vaddr decompose(lib::u64 va) noexcept;

/* `decompose` 的逆运算。与它构成往返性质（可被 static_assert 检验）。 */
[[nodiscard]] lib::u64 compose(Vaddr v) noexcept;

/* Sv39 的**规范形**检查：bit 63:39 必须全等于 bit 38。
 * 非规范地址会触发页错误——所以这条是"这个 va 是否可映射"的前置判断。 */
[[nodiscard]] bool is_canonical(lib::u64 va) noexcept;

/* 把 va 规范化（符号扩展到 39 位）。非规范输入经此变成规范形式。 */
[[nodiscard]] lib::u64 canonicalize(lib::u64 va) noexcept;

/* Sv39 的 VA 上界（下半天）。 */
inline constexpr lib::u64 Sv39_lower_limit = 0x0000'0040'0000'0000ull;

} // namespace kernel::vm

#endif
