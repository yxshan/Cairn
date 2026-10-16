#ifndef KERNEL_CAP_RIGHTS_HPP
#define KERNEL_CAP_RIGHTS_HPP

/**
 * @brief cap：运行期的权利掩码代数。
 *
 * @resp    在运行期判定"请求的权利是否被覆盖"，并提供静默降级与交集两个运算，
 *          供槽位层核对与派生使用。
 * @nonresp 不定义权利位本身：位名由各对象类型（Frame / File 等）给出，
 *          本模块只把它们当成掩码来算，不解释任何一位的含义，也不做授权策略判断。
 * @onfail  纯函数，不失败也不报错：越权的请求不抛异常，而是被静默降成源集合的子集。
 *
 * @note 与 `lib::Cap` 的分工：`lib::Cap<T,G,S>` 在类型里表达权利（编译期，
 *       参见 C4 与 S5.1）；cap 在槽位里存运行期授予，并在每次取用时核对
 *       `S ⊆ slot.rights`，这是运行期的那道闸门（参见 C3）。
 * @note 两道闸门同时存在不是冗余：类型层挡住"放大"这个表达式；
 *       运行期层挡住"拿着一个合法类型去用超出授予的权利"（跨主体传递后的必然情形）。
 * @note 纯核心定义在 `src/cap/core_rights.cpp`（参见 F1 与 ADR-0019 §1.2 的
 *       "实现 + 转发"）。
 */

#include <kernel/lib/types.hpp>

namespace kernel::cap {

/* 本模块内部一律用 u16 表示权利掩码、u8 表示通用层 —— 具体是哪个对象类型的掩码，
 * 由调用方按类型保证（ADL/模板在更上层）。 */
using lib::u8;
using lib::u16;
using lib::usize;

/**
 * @brief 请求的权利是否被持有者覆盖。
 * @param[in] requested 想要的权利掩码。
 * @param[in] held      当前持有的权利掩码。
 * @return 每一位都被 `held` 覆盖时返回 true。
 * @note 这是运行期的判据（参见 C3）：只比较掩码，不管这些位属于哪个对象类型。
 */
[[nodiscard]] bool rights_covered(u16 requested, u16 held) noexcept;

/**
 * @brief 静默降级：拿回"不超过源"的那个集合。
 * @param[in] held      源（持有的）权利掩码。
 * @param[in] requested 想要的权利掩码。
 * @return 两个掩码的交集。
 * @note 越权不报错是设计选择（参见 C3）：调用点因此不必为"多要了一位"写错误分支；
 *       代价是请求被悄悄削弱，需要察觉削弱的调用方必须自己比较返回值。
 */
[[nodiscard]] u16 attenuate(u16 held, u16 requested) noexcept;

/**
 * @brief 掩码相交。
 * @param[in] a 掩码一。
 * @param[in] b 掩码二。
 * @return 逐位与的结果。
 * @note 派生只走这一条路 —— 本模块不提供并集：能力系统的方向是只能收窄，
 *       给出并集就等于给出一条放大的捷径。
 */
[[nodiscard]] u16 intersect(u16 a, u16 b) noexcept;

} // namespace kernel::cap

#endif
