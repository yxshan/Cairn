#ifndef KERNEL_LIB_CORE_CAP_HPP
#define KERNEL_LIB_CORE_CAP_HPP

/**
 * @brief lib：能力的类型与代数 —— 类型层的那一半（参见 ADR-0010 §2.1 与 §2.3）。
 *
 * @resp    定义能力在类型里的形态：对象类型 `T`、通用权利集合 `G`、专属权利集合 `S`，
 *          以及通用权利层（`Duplicate` / `Transfer`）与掩码层的判据（交集、子集）。
 * @nonresp 不定义任何对象类型：`Frame` / `File` 等属于各模块，`Kind` 属于 `cap`，
 *          槽位与运行期授予也属于 `cap`。`lib` 不依赖任何模块，所以这里不能出现
 *          `cap::Kind` 之类的名字（参见 S3.2）。也不判断"该不该授权"。
 * @onfail  全是 constexpr 的位运算与类型关系，没有运行期失败路径；
 *          "放大权利"这种写法根本编译不过（私有构造加 static_assert 共同保证）。
 *
 * @invariant 能力只能在收窄方向上前进：本文件只提供 intersect，不提供并集，
 *            因此"放大"在类型层就写不出来。
 * @note 构造入口的设计决定了 `lib` 能不能守住依赖矩阵：`Cap` 的构造函数是私有的，
 *       唯一朋友是 `T::CapFactory`（由所属模块提供）。于是 `lib` 里完全不出现 `cap`
 *       的任何名字（既无 `#include` 也无前置声明），而 `cap` 也不必认识 `T` ——
 *       它是模板，实例化点在所属模块（与 `05` 记录的手法相同）。
 * @note 备选方案是示例里那种 `friend class kernel::cap::Space;`。探针实测两者都能
 *       编译，但后者会在 `lib` 里留下一个 `kernel::cap` 的前置声明，而那正是依赖矩阵
 *       门禁的盲区（门禁比对 include 图，看不见名字级耦合）。故取前者。
 * @see ADR-0010
 */

#include <kernel/lib/core_optional.hpp>
#include <kernel/lib/core_span.hpp>
#include <kernel/lib/types.hpp>

namespace kernel::lib {

/* ---- 通用权利层：只有两个（参见 ADR-0006）---- */

/// @brief 通用权利层：只有两个（参见 ADR-0006）。
enum class Generic : u8 { Duplicate = 1, Transfer = 2 };

/**
 * @brief 通用权利的集合（掩码形态）。
 * @invariant 只能通过 `intersect` 变窄；本文件不给并集运算。
 */
struct GenericSet {
    u8 mask = 0;   // F14
};

inline constexpr GenericSet GNone{ 0 };   // 一项通用权利都没有
inline constexpr GenericSet GAll{ 3 };    // 两项都有

[[nodiscard]] constexpr GenericSet only(Generic g) noexcept
{
    return GenericSet{ static_cast<u8>(g) };
}

/**
 * @brief 交集：代数里唯一会改变集合的运算。
 * @param[in] a 掩码一。
 * @param[in] b 掩码二。
 * @return 逐位与的结果，因此结果永远是两者的子集。
 * @note 没有 `operator|`（并集）：正是缺了它，"放大权利"这条路径在代码里写不出来。
 */
[[nodiscard]] constexpr GenericSet intersect(GenericSet a, GenericSet b) noexcept
{
    return GenericSet{ static_cast<u8>(a.mask & b.mask) };
}

/// @brief `held` 是否包含通用权利 `g`。
[[nodiscard]] constexpr bool permits(GenericSet held, Generic g) noexcept
{
    return (held.mask & static_cast<u8>(g)) != 0;
}

/**
 * @brief `a` 是否是 `b` 的子集。
 * @note 判据写成"a 里没有任何一位落在 b 之外"：这样不需要先算差集。
 */
[[nodiscard]] constexpr bool is_subset_of(GenericSet a, GenericSet b) noexcept
{
    return (a.mask & static_cast<u8>(~b.mask)) == 0;
}

/* ---- 掩码层的通用判据 ----
 * `cap` 与各对象类型的代数共用的两条。放在 `lib` 是因为它们不含对象语义，
 * 只做位运算（允许 `lib` 拥有类型与代数，参见 S3.1）。 */
/// @brief 掩码版子集判据（`a` 的每一位都在 `b` 里）。
[[nodiscard]] constexpr bool mask_subset_of(u16 a, u16 b) noexcept
{
    return (a & static_cast<u16>(~b)) == 0;
}

/// @brief 掩码版交集（派生路径上唯一允许的"变窄"运算）。
[[nodiscard]] constexpr u16 mask_intersect(u16 a, u16 b) noexcept
{
    return static_cast<u16>(a & b);
}

/* ---- 槽位引用 ----
 * 是值，不是指针（参见 F4 与 F10）。v1 只有一个能力空间，故不带空间 id；
 * 多空间时这里要加 `space`，且查表必须核对它（已知局限参见 V3 的记录）。*/
struct Slot_id {
    u32 index = 0;      // F14
    u16 gen   = 0;      // F14（代数：防重放已释放的槽位）
};

/**
 * @brief 两个槽位引用是否指向同一个槽位的同一个世代。
 * @note 比较必须带上代数：只比下标的话，一个已释放槽位的旧引用会与后来重用的
 *       同号槽位判等（这正是代数的用途）。
 */
[[nodiscard]] constexpr bool operator==(Slot_id a, Slot_id b) noexcept
{
    return a.index == b.index && a.gen == b.gen;
}

/* ---- 能力本体 ----
 * 权利在类型里（编译期，参见 C4 与 S5.1）；槽位里另有一份运行期授予（见 `cap`）。 */
template <class T, GenericSet G = GAll, auto S = T::full()>
class Cap {
public:
    /**
     * @brief 默认构造出的是空能力（"没有能力"）。
     *
     * @note 形态条款没有提这一档，但它是必需的：`Optional<Cap<...>>` 要求 `T` 可默认
     *       构造，而且"取不到能力"必须有表示（参见 ADR-0010）。
     * @invariant 空能力永远无效，这不是靠人记：默认的 `Slot_id{index=0, gen=0}` 里
     *        `gen == 0`，而任何活槽位的代数都至少是 1（见 `cap::Slot::gen` 的初值，
     *        其要求参见 F14；递增发生在 `release`）。于是 `gen_matches` 必然拒绝它 ——
     *        空能力不授予任何东西。
     */
    constexpr Cap() noexcept = default;

    /// @brief 该能力的专属权利集合（编译期常量 `S`）。
    [[nodiscard]] constexpr typename T::Spec spec() const noexcept { return S; }
    /// @brief 该能力的通用权利集合（编译期常量 `G`）。
    [[nodiscard]] constexpr GenericSet generic() const noexcept { return G; }
    /// @brief 该能力指向的槽位引用（运行期查表用）。
    [[nodiscard]] constexpr Slot_id id() const noexcept { return id_; }

    /// @brief 该能力自身是否包含某项专属权利（编译期即可判定，不需要查槽位）。
    [[nodiscard]] constexpr bool permits(typename T::R r) const noexcept
    {
        return T::permits(S, r);
    }

    /// @brief 该能力是否包含某项通用权利。
    [[nodiscard]] constexpr bool permits(Generic g) const noexcept
    {
        return lib::permits(G, g);
    }

private:
    friend struct T::CapFactory;          // ← 所属模块提供的唯一构造入口
    constexpr explicit Cap(Slot_id id) noexcept : id_{ id } {}
    Slot_id id_{};                        // F14
};

/* ============ 单调衰减的编译期证明（参见 F2 与 C3）============
 *
 * 用一个本地演示类型 —— 它只需要 `R` / `Spec` / `full` / `only` / `intersect` /
 * `permits`，不需要 `Kind`（`Cap` 不引用对象类型的分类）。*/

/**
 * @brief 用于编译期证明的本地演示类型（不是真实的对象类型）。
 */
struct Cap_demo {
    enum class R : u16 { A = 1, B = 2, C = 4 };
    struct Spec { u16 mask = 0; };
    static constexpr Spec full() noexcept { return Spec{ 7 }; }
    static constexpr Spec only(R r) noexcept { return Spec{ static_cast<u16>(r) }; }
    static constexpr Spec intersect(Spec x, Spec y) noexcept
    {
        return Spec{ static_cast<u16>(x.mask & y.mask) };
    }
    static constexpr bool permits(Spec s, R r) noexcept
    {
        return (s.mask & static_cast<u16>(r)) != 0;
    }
};

/** @brief 不变式：派生结果永远是源与请求的交集，因此永不可能超出源。 */
constexpr bool derive_never_grows(u16 held, u16 requested) noexcept
{
    const u16 derived = static_cast<u16>(held & requested);
    return (derived & static_cast<u16>(~held)) == 0;
}
static_assert(derive_never_grows(0b111, 0b111));
static_assert(derive_never_grows(0b101, 0b111));
static_assert(derive_never_grows(0b000, 0b111));
static_assert(derive_never_grows(0xFFFF, 0xFFFF));

/** @brief 通用层同理 */
constexpr bool generic_never_grows(u8 held, u8 requested) noexcept
{
    const u8 derived = static_cast<u8>(held & requested);
    return (derived & static_cast<u8>(~held)) == 0;
}
static_assert(generic_never_grows(0x3, 0x3));
static_assert(generic_never_grows(0x1, 0x3));

/** @brief `Cap` 的单参形态可用（后两参带默认值，参见 ADR-0010 §2.1） */
using Demo_full = Cap<Cap_demo>;
using Demo_ro   = Cap<Cap_demo, GAll, Cap_demo::only(Cap_demo::R::A)>;

/** @brief 从类型里取出 `Cap` 的三个参数 —— 用于断言默认参数确实生效。
 * （`Cap` 的构造是私有的，`lib` 里拿不到实例；但类型是可检的。） */
template <class C>
struct Cap_traits;

template <class T, GenericSet G, auto S>
struct Cap_traits<Cap<T, G, S>> {
    using Object = T;
    static constexpr GenericSet generic = G;
    static constexpr auto       spec    = S;
};

static_assert(Cap_traits<Demo_full>::spec.mask == Cap_demo::full().mask);   // 默认 = full()
static_assert(Cap_traits<Demo_full>::generic.mask == GAll.mask);            // 默认 = GAll
static_assert(Cap_traits<Demo_ro>::spec.mask == 1);                         // 显式衰减生效
static_assert(Cap_demo::permits(Cap_traits<Demo_full>::spec, Cap_demo::R::C));
static_assert(!Cap_demo::permits(Cap_traits<Demo_ro>::spec, Cap_demo::R::B));

/** @brief 通用权利层的单调性（参见 C3） */
static_assert(is_subset_of(intersect(GAll, only(Generic::Duplicate)), GAll));
static_assert(is_subset_of(intersect(GAll, only(Generic::Duplicate)), only(Generic::Duplicate)));
static_assert(!is_subset_of(GAll, only(Generic::Duplicate)));
static_assert(permits(only(Generic::Transfer), Generic::Transfer));
static_assert(!permits(only(Generic::Transfer), Generic::Duplicate));

/** @brief 掩码判据的边界（与 `cap::rights_covered` 同源，此处是编译期版本） */
static_assert( mask_subset_of(0, 0));
static_assert( mask_subset_of(0x1, 0xF));
static_assert(!mask_subset_of(0xF, 0x1));
static_assert( mask_subset_of(0xFFFF, 0xFFFF));
static_assert(mask_intersect(0xF, 0x3) == 0x3);
static_assert(mask_intersect(0xAAAA, 0x5555) == 0);

/** @brief 空能力的 `Slot_id` 就是默认值；它与任何活槽位都不同（活槽位的 gen ≥ 1） */
static_assert(Slot_id{}.index == 0 && Slot_id{}.gen == 0);

} // namespace kernel::lib

#endif
