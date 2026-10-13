#ifndef KERNEL_CAP_RIGHTS_HPP
#define KERNEL_CAP_RIGHTS_HPP

/* cap：运行期的权利代数（V3）。
 *
 * 与 `lib::Cap` 的分工：
 *   `lib::Cap<T,G,S>` 在**类型里**表达权利（编译期，C4/S5.1）。
 *   `cap` 在**槽位里**存运行期授予，并在每次取用时核对 `S ⊆ slot.rights`
 *   —— 这是 C3 的**第二道闸门**。
 *
 *   两道同时存在不是冗余：类型层挡住"放大"这个表达式；运行期层挡住
 *   "拿着一个合法类型去用超出授予的权利"（跨主体传递后的必然情形）。
 *
 * 纯核心定义在 `src/cap/core_rights.cpp`（F1 + ADR-0019 §1.2 的"实现 + 转发"）。*/

#include <kernel/lib/types.hpp>

namespace kernel::cap {

/* 本模块内部一律用 u16 表示权利掩码、u8 表示通用层 —— 具体是哪个对象类型的掩码，
 * 由调用方按类型保证（ADL/模板在更上层）。 */
using lib::u8;
using lib::u16;
using lib::usize;

/* 请求的权利是否被持有者覆盖。C3 的运行期判据。 */
[[nodiscard]] bool rights_covered(u16 requested, u16 held) noexcept;

/* 静默降级：拿回"不超过源"的那个集合（C3 的实现方式：越权不报错）。 */
[[nodiscard]] u16 attenuate(u16 held, u16 requested) noexcept;

/* 相交。派生只走这一条路 —— 本模块**不提供并集**。 */
[[nodiscard]] u16 intersect(u16 a, u16 b) noexcept;

} // namespace kernel::cap

#endif
