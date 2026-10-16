#include <kernel/cap/space.hpp>

/**
 * @brief 槽位判定的纯运算：这个槽位是否满足一次取用、代数是否匹配。
 *
 * @resp    回答两个问题：槽位此刻是否「活着且类型相符且授予覆盖」，
 *          以及槽位里记的代数是否与调用方手里的编号一致。
 * @nonresp 不修改任何槽位，不做分配，不认识「主体 / 进程」这一层；
 *          派生与释放的簿记在 space.cpp 里。
 * @onfail  两个函数都是 constexpr 纯谓词，失败即返回 false，没有别的失败路径。
 *
 * @note 纯核心约束：不出现 volatile、内联汇编、分配。
 *       这两条判定是运行期闸门，会被中断上下文调用，故必须无副作用。
 * @see ADR-0019
 */

namespace kernel::cap {

namespace {

/* 判定顺序是刻意的：先查「活着」，再查「类型」，最后查「授予」。
 * 已释放的槽位内容不可信（可能残留旧对象），所以必须最先排除，
 * 否则一个被释放又侥幸未被改写的槽位会通过后面的检查。 */
constexpr bool slot_grants_impl(Slot const& s, Kind k, u16 rights, u8 generic) noexcept
{
    if (!s.live) { return false; }                              // 已释放
    if (s.kind != k) { return false; }                          // 类型不符
    if (!lib::mask_subset_of(rights, s.rights)) { return false; } // 运行期闸门：请求不得超出授予
    // 通用层与专属权利走同一条包含判定：通用层放大同样是放大，不能只挡专属权利。
    return lib::mask_subset_of(static_cast<u16>(generic), static_cast<u16>(s.generic));
}

constexpr bool gen_matches_impl(Slot const& s, u16 gen) noexcept { return s.gen == gen; }

} // namespace

/**
 * @brief 槽位是否满足一次取用（活着 + 类型相符 + 授予覆盖请求）。
 *
 * @param[in] s       待判定的槽位。
 * @param[in] k       本次取用要用的对象类型。
 * @param[in] rights  本次取用要求的专属权利掩码。
 * @param[in] generic 本次取用要求的通用层掩码。
 * @return 四者全部满足时为 true。
 *
 * @pre   s 必须是本进程能力空间里的一个槽位副本。
 * @post  返回 true 时，rights 与 generic 分别是 s.rights 与 s.generic 的子集。
 * @note  这是机制查询：判出满足之后是否放行，由调用方按策略决定。
 */
bool slot_grants(Slot const& s, Kind k, u16 rights, u8 generic) noexcept
{
    return slot_grants_impl(s, k, rights, generic);
}

/**
 * @brief 槽位代数是否与调用方手里的代数一致。
 *
 * @param[in] s   待判定的槽位。
 * @param[in] gen 调用方持有的代数。
 * @return 相同为 true。
 *
 * @note 代数只增不减，所以代数不符就意味着这个编号属于「这个槽位的上一世」——
 *       用它去取用就是在重放一个已释放的编号，必须拒绝。
 */
bool gen_matches(Slot const& s, u16 gen) noexcept { return gen_matches_impl(s, gen); }

/* 编译期证明：下面这些断言把「运行期闸门」的真值表固定下来。
 * 断言在宿主编译器上求值，因此闸门一旦被改坏，编译就通不过。 */

namespace {

constexpr Slot make(Kind k, u16 rights, u8 generic, bool live = true) noexcept
{
    Slot s{};
    s.kind = k; s.rights = rights; s.generic = generic; s.live = live;
    return s;
}

} // namespace

/* 活着 + 类型相符 + 权利被覆盖 —— 三者缺一不可 */
static_assert( slot_grants_impl(make(Kind::Frame, 0xF, 0x3), Kind::Frame, 0x1, 0x1));
static_assert( slot_grants_impl(make(Kind::Frame, 0xF, 0x3), Kind::Frame, 0xF, 0x3));
static_assert(!slot_grants_impl(make(Kind::Frame, 0xF, 0x3), Kind::Frame, 0x10, 0x1));  // 越权
static_assert(!slot_grants_impl(make(Kind::Frame, 0x1, 0x3), Kind::Frame, 0x2, 0x1));  // 越权
static_assert( slot_grants_impl(make(Kind::Frame, 0x1, 0x3), Kind::Frame, 0x0, 0x1));  // 请求 0 恒可
static_assert(!slot_grants_impl(make(Kind::File, 0xF, 0x3), Kind::Frame, 0x1, 0x1));   // 类型不符
static_assert(!slot_grants_impl(make(Kind::Frame, 0xF, 0x3, false), Kind::Frame, 0x1, 0x1)); // 已释放

/* 通用层同样受「派生不得放大」这条规则约束：
 * 只挡专属权利、放过通用层，等于给了一条绕过收窄的旁路。 */
static_assert( slot_grants_impl(make(Kind::Frame, 0x1, 0x3), Kind::Frame, 0x1, 0x1));
static_assert(!slot_grants_impl(make(Kind::Frame, 0x1, 0x1), Kind::Frame, 0x1, 0x2));  // 通用层越权

/* 代数 */
static_assert( gen_matches_impl(make(Kind::Frame, 0x1, 0x0), 1));
static_assert(!gen_matches_impl(make(Kind::Frame, 0x1, 0x0), 2));

} // namespace kernel::cap
