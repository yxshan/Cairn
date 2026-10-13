#ifndef KERNEL_LIB_CORE_CAP_HPP
#define KERNEL_LIB_CORE_CAP_HPP

/* lib：能力的**类型与代数**（ADR-0010 §2.1/§2.3）。
 *
 * `lib` 在这里只定义"能力长什么样"，**不定义任何对象类型**——
 * 对象类型（`Frame`/`File`/…）属于各模块，且 `Kind` 属于 `cap`
 * （S3.2：`lib → 任何模块 ✗`，所以 `lib` 里不能出现 `cap::Kind`）。
 *
 * 构造入口的设计（这一条决定了 `lib` 能不能守住矩阵）：
 *   `Cap` 的构造函数是**私有**的，唯一朋友是 **`T::CapFactory`** —— 由**所属模块**提供。
 *   ⇒ `lib` 里**完全不出现 `cap` 的任何名字**（既无 include 也无前置声明）。
 *   ⇒ 而 `cap` 也不必认识 `T`：它是模板，**实例化点在所属模块**（05 §0 的手法）。
 *
 *   备选是 ADR-0010 示例里的 `friend class kernel::cap::Space;`。探针实测**两者都能编译**，
 *   但后者会在 `lib` 里留下一个 `kernel::cap` 的前置声明 —— 那是 S3.2 的**门禁盲区**
 *   （门禁比对 `#include` 图，看不见名字级耦合）。故取前者。*/

#include <kernel/lib/core_optional.hpp>
#include <kernel/lib/core_span.hpp>
#include <kernel/lib/types.hpp>

namespace kernel::lib {

/* ---- 通用权利层（ADR-0006：只有两个）---- */

enum class Generic : u8 { Duplicate = 1, Transfer = 2 };

struct GenericSet {
    u8 mask = 0;   // F14
};

inline constexpr GenericSet GNone{ 0 };
inline constexpr GenericSet GAll{ 3 };

[[nodiscard]] constexpr GenericSet only(Generic g) noexcept
{
    return GenericSet{ static_cast<u8>(g) };
}

/* 代数只提供 **intersect**（只会变小）。**没有 `operator|`** —— C3 因此写不出来。 */
[[nodiscard]] constexpr GenericSet intersect(GenericSet a, GenericSet b) noexcept
{
    return GenericSet{ static_cast<u8>(a.mask & b.mask) };
}

[[nodiscard]] constexpr bool permits(GenericSet held, Generic g) noexcept
{
    return (held.mask & static_cast<u8>(g)) != 0;
}

[[nodiscard]] constexpr bool is_subset_of(GenericSet a, GenericSet b) noexcept
{
    return (a.mask & static_cast<u8>(~b.mask)) == 0;
}

/* ---- 掩码层的通用判据 ----
 * `cap` 与各对象类型的代数共用的两条。放在 `lib` 是因为它们**不含对象语义**，
 * 只做位运算（S3.1 允许 `lib` 拥有类型与代数）。 */
[[nodiscard]] constexpr bool mask_subset_of(u16 a, u16 b) noexcept
{
    return (a & static_cast<u16>(~b)) == 0;
}

[[nodiscard]] constexpr u16 mask_intersect(u16 a, u16 b) noexcept
{
    return static_cast<u16>(a & b);
}

/* ---- 槽位引用 ----
 * 是**值**，不是指针（F4/F10）。v1 只有一个能力空间，故不带空间 id；
 * 多空间时这里要加 `space`，且查表必须核对它（见 V3 记录的已知局限）。*/
struct Slot_id {
    u32 index = 0;      // F14
    u16 gen   = 0;      // F14（代数：防重放已释放的槽位）
};

[[nodiscard]] constexpr bool operator==(Slot_id a, Slot_id b) noexcept
{
    return a.index == b.index && a.gen == b.gen;
}

/* ---- 能力本体 ----
 * 权利在**类型里**（编译期，C4/S5.1）；槽位里另有一份运行期授予（见 `cap`）。 */
template <class T, GenericSet G = GAll, auto S = T::full()>
class Cap {
public:
    /* **空能力**（"没有能力"）。ADR-0010 的形态没提这一档，但它是必需的：
     *   `Optional<Cap<...>>` 需要 `T` 可默认构造；而且"取不到能力"必须有表示。
     *
     * 空能力**永远无效**，这不是靠人记：默认的 `Slot_id{index=0, gen=0}` 里 `gen == 0`，
     * 而任何活槽位的代数都 ≥ 1（见 `cap::Slot::gen` 的 F14 初值与 `release` 的递增）。
     * 于是 `gen_matches` 必然拒绝它 —— 空能力不授予任何东西。 */
    constexpr Cap() noexcept = default;

    [[nodiscard]] constexpr typename T::Spec spec() const noexcept { return S; }
    [[nodiscard]] constexpr GenericSet generic() const noexcept { return G; }
    [[nodiscard]] constexpr Slot_id id() const noexcept { return id_; }

    /* 该能力**自身**是否包含某项专属权利（编译期即可判定）。 */
    [[nodiscard]] constexpr bool permits(typename T::R r) const noexcept
    {
        return T::permits(S, r);
    }

    /* 该能力是否包含某项通用权利。 */
    [[nodiscard]] constexpr bool permits(Generic g) const noexcept
    {
        return lib::permits(G, g);
    }

private:
    friend struct T::CapFactory;          // ← 所属模块提供的唯一构造入口
    constexpr explicit Cap(Slot_id id) noexcept : id_{ id } {}
    Slot_id id_{};                        // F14
};

/* ================= F2：C3（单调衰减）的编译期证明 =================
 *
 * 用一个**本地**演示类型 —— 它只需要 `R`/`Spec`/`full`/`only`/`intersect`/`permits`，
 * 不需要 `Kind`（`Cap` 不引用对象类型分类）。*/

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

/* 不变式：**派生结果永远是源与请求的交集**，因此永不可能超出源。 */
constexpr bool derive_never_grows(u16 held, u16 requested) noexcept
{
    const u16 derived = static_cast<u16>(held & requested);
    return (derived & static_cast<u16>(~held)) == 0;
}
static_assert(derive_never_grows(0b111, 0b111));
static_assert(derive_never_grows(0b101, 0b111));
static_assert(derive_never_grows(0b000, 0b111));
static_assert(derive_never_grows(0xFFFF, 0xFFFF));

/* 通用层同理 */
constexpr bool generic_never_grows(u8 held, u8 requested) noexcept
{
    const u8 derived = static_cast<u8>(held & requested);
    return (derived & static_cast<u8>(~held)) == 0;
}
static_assert(generic_never_grows(0x3, 0x3));
static_assert(generic_never_grows(0x1, 0x3));

/* `Cap` 的单参形态可用（ADR-0010 §2.1：后两参带默认值） */
using Demo_full = Cap<Cap_demo>;
using Demo_ro   = Cap<Cap_demo, GAll, Cap_demo::only(Cap_demo::R::A)>;

/* 从类型里取出 `Cap` 的三个参数 —— 用于断言默认参数确实生效。
 * （`Cap` 的构造是私有的，`lib` 里拿不到实例；但**类型**是可检的。） */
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

/* 通用权利层的 C3 */
static_assert(is_subset_of(intersect(GAll, only(Generic::Duplicate)), GAll));
static_assert(is_subset_of(intersect(GAll, only(Generic::Duplicate)), only(Generic::Duplicate)));
static_assert(!is_subset_of(GAll, only(Generic::Duplicate)));
static_assert(permits(only(Generic::Transfer), Generic::Transfer));
static_assert(!permits(only(Generic::Transfer), Generic::Duplicate));

/* 掩码判据的边界（与 `cap::rights_covered` 同源，此处是编译期版本） */
static_assert( mask_subset_of(0, 0));
static_assert( mask_subset_of(0x1, 0xF));
static_assert(!mask_subset_of(0xF, 0x1));
static_assert( mask_subset_of(0xFFFF, 0xFFFF));
static_assert(mask_intersect(0xF, 0x3) == 0x3);
static_assert(mask_intersect(0xAAAA, 0x5555) == 0);

/* 空能力的 `Slot_id` 就是默认值；它与任何活槽位都不同（活槽位的 gen ≥ 1） */
static_assert(Slot_id{}.index == 0 && Slot_id{}.gen == 0);

} // namespace kernel::lib

#endif
