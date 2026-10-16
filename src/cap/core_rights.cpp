#include <kernel/cap/rights.hpp>

/**
 * @brief 权利掩码的纯运算：覆盖检查、衰减（取交集）、交集。
 *
 * @resp    只做位运算本身 —— 判定「请求的权利是否被持有者覆盖」，
 *          以及「按请求收窄持有者的权利」这两件事。
 * @nonresp 不保存任何状态，不判断某个主体该不该持有某项权利（那是调用方的策略）；
 *          也不认识能力槽位本身（见本目录的 space.cpp）。
 * @onfail  本文件全部函数都是 constexpr 纯函数，没有失败路径：不分配、不抛异常、
 *          不返回错误码。参数越界不可能发生（都是定宽整数掩码）。
 *
 * @note 纯核心约束：不出现 volatile、内联汇编、分配，也不调用 arch:: / dev::。
 *       因此本文件可以在宿主编译器上求值，下面的 static_assert 才有意义。
 * @see ADR-0019
 */

namespace kernel::cap {

namespace {

/* 为什么写成位运算而不是逐位循环：这是内层闸门，每次取用能力都要过一遍。
 * 位运算无分支、无副作用，因而既能被 constexpr 求值，也能在中断上下文里安全调用。 */
constexpr bool rights_covered_impl(u16 requested, u16 held) noexcept
{
    // 先取「请求位里没被持有位覆盖的那些」，再看这个差集是否为空。
    return (requested & static_cast<u16>(~held)) == 0;
}

/* 衰减即取交集：结果只会比 held 小，绝不可能新增一位 ——
 * 这正是「派生只能收窄」这条安全结论的代数形式。 */
constexpr u16 attenuate_impl(u16 held, u16 requested) noexcept
{
    return static_cast<u16>(held & requested);
}

constexpr u16 intersect_impl(u16 a, u16 b) noexcept
{
    return static_cast<u16>(a & b);
}

} // namespace

/**
 * @brief 判断请求的权利是否全部被持有者覆盖。
 *
 * @param[in] requested 本次操作要求的权利掩码。
 * @param[in] held      调用方当前持有的权利掩码。
 * @return 请求的每一位都在 held 里置位时为 true，否则 false。
 *
 * @post  成功（返回 true）后，requested 是 held 的子集。
 * @note  这是机制层的判定，不含策略：判出覆盖之后是否放行，由调用方决定。
 */
bool rights_covered(u16 requested, u16 held) noexcept
{
    return rights_covered_impl(requested, held);
}

/**
 * @brief 按请求把持有的权利收窄（衰减），返回收窄后的掩码。
 *
 * @param[in] held      当前持有的权利掩码。
 * @param[in] requested 希望得到的权利掩码。
 * @return 两者的交集。
 *
 * @post  返回值恒为 held 的子集（见下面的编译期证明），因此不可能放大权利。
 */
u16 attenuate(u16 held, u16 requested) noexcept { return attenuate_impl(held, requested); }

/**
 * @brief 取两个权利掩码的交集。
 *
 * @param[in] a 一侧掩码。
 * @param[in] b 另一侧掩码。
 * @return 同时置位的那些位。
 *
 * @invariant 交换律、幂等律、有界性（结果被两侧分别覆盖）均成立，见下面对应的断言。
 */
u16 intersect(u16 a, u16 b) noexcept { return intersect_impl(a, b); }

/* 编译期证明：衰减永不放大权利的闸门。
 * 这些断言在宿主编译器上求值，因此「派生不能放大」不是靠纪律维持，而是编译不过。 */

/* 核心不变式：衰减的结果永远被源覆盖 —— 这就是「派生不能放大」。 */
constexpr bool attenuate_never_exceeds_source(u16 held, u16 requested) noexcept
{
    return rights_covered_impl(attenuate_impl(held, requested), held);
}
static_assert(attenuate_never_exceeds_source(0x0, 0xF));
static_assert(attenuate_never_exceeds_source(0xF, 0xF));
static_assert(attenuate_never_exceeds_source(0x5, 0xF));
static_assert(attenuate_never_exceeds_source(0xF, 0x0));
static_assert(attenuate_never_exceeds_source(0xFFFF, 0xFFFF));

/* 全 0 是吸收元：衰减到 0 之后再也回不去（取交集只会更小）。 */
static_assert(attenuate_impl(0, 0xFFFF) == 0);
static_assert(attenuate_impl(attenuate_impl(0xF, 0x3), 0xF) == 0x3);

/* 覆盖检查的边界：空集恒被覆盖、请求 0 恒可、多出的位必须判否。 */
static_assert( rights_covered_impl(0, 0));
static_assert( rights_covered_impl(0x0, 0xF));
static_assert( rights_covered_impl(0xF, 0xF));
static_assert(!rights_covered_impl(0xF, 0x0));
static_assert(!rights_covered_impl(0x2, 0x1));
static_assert( rights_covered_impl(0x1, 0x3));

/* 交集对称、有界、幂等 */
constexpr bool intersect_is_bounded(u16 a, u16 b) noexcept
{
    // 有界 = 结果同时被两侧覆盖；这一条成立，「交集不会放大权利」才成立。
    return rights_covered_impl(intersect_impl(a, b), a) &&
           rights_covered_impl(intersect_impl(a, b), b);
}
static_assert(intersect_is_bounded(0xF, 0x3));
static_assert(intersect_is_bounded(0x0, 0xF));
static_assert(intersect_is_bounded(0xAAAA, 0x5555));
static_assert(intersect_impl(0xF, 0x3) == intersect_impl(0x3, 0xF));
static_assert(attenuate_impl(attenuate_impl(0xF, 0x6), 0x6) == 0x6);

} // namespace kernel::cap
