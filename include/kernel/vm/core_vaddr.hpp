#ifndef KERNEL_VM_CORE_VADDR_HPP
#define KERNEL_VM_CORE_VADDR_HPP

/**
 * @brief vm：虚拟地址的分解与合成（纯核心，参见 F1）。
 *
 * @resp    把一个 Sv39 虚拟地址拆成三级页号与页内偏移，以及反过来的合成、
 *          规范形判定与规范化。
 * @nonresp 不碰页表、不做映射判定：本模块只做地址算术，PTE 的位域属于 `arch`
 *          （分工参见 S3.1）。
 * @onfail  没有失败返回：任何 64 位输入都得到一个分解结果，是否可用由调用方
 *          用 `is_canonical` 判断。
 *
 * @note 本接口的形状来自标准自己的样例附录 E.1 —— 逐字实现，
 *       以便标准与代码可以互为对照。
 * @note 定义在 `src/vm/core_vaddr.cpp`。
 */

#include <kernel/lib/core_optional.hpp>
#include <kernel/lib/types.hpp>

namespace kernel::vm {

/** @brief Sv39：39 位 VA = 9 + 9 + 9 位页号 + 12 位页内偏移。 */
struct Vaddr {
    lib::u16 vpn2   = 0;   // F14
    lib::u16 vpn1   = 0;
    lib::u16 vpn0   = 0;
    lib::u16 offset = 0;
};

/**
 * @brief 把一个虚拟地址拆成三级页号与页内偏移。
 * @param[in] va 64 位虚拟地址（高位不参与，只有低 39 位有效）。
 * @return 分解结果。
 * @pre   调用方若关心合法性，应先用 `is_canonical` 判断。
 */
[[nodiscard]] Vaddr decompose(lib::u64 va) noexcept;

/** @brief `decompose` 的逆运算。与它构成往返性质（可被 static_assert 检验）。 */
[[nodiscard]] lib::u64 compose(Vaddr v) noexcept;

/** @brief Sv39 的规范形检查：bit 63:39 必须全等于 bit 38。
 * 非规范地址会触发页错误——所以这条是"这个 va 是否可映射"的前置判断。 */
[[nodiscard]] bool is_canonical(lib::u64 va) noexcept;

/** @brief 把 va 规范化（符号扩展到 39 位）。非规范输入经此变成规范形式。 */
[[nodiscard]] lib::u64 canonicalize(lib::u64 va) noexcept;

/** @brief Sv39 的 VA 上界（下半天）。 */
inline constexpr lib::u64 Sv39_lower_limit = 0x0000'0040'0000'0000ull;

} // namespace kernel::vm

#endif
