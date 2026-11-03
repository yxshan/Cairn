#ifndef KERNEL_CAP_SPACE_HPP
#define KERNEL_CAP_SPACE_HPP

/**
 * @brief 能力表：创建、派生（只能收窄）、衰减、释放。
 *
 * @resp    保存每个主体（进程）持有的能力槽位，及其权利与代数（generation）；
 *          提供收窄式派生 —— 派生出的能力，其权利只能是来源的子集。
 * @nonresp 判断"该不该授权"。本模块只回答"这个槽位持有什么"，
 *          是否放行由调用方按策略决定；跨主体传递见 ipc 模块。
 * @onfail  槽位无效或代数不匹配时返回空 Optional 或 false，不 panic；
 *          调用方必须处理该失败。参见 S4.5。
 *
 * @invariant 权利要真正生效，两层必须同时满足：
 *   1. 类型层 lib::Cap<T, G, S>：编译期的权利上界。收窄后的类型不可能构造出
 *      放大权利的能力，因此"放大"这个写法根本编译不过。
 *   2. 槽位层 Slot.rights：运行期的唯一真相。能力跨主体传递之后，接收方的
 *      静态类型合法，但实际授予可能更窄 —— slot_grants 检查的就是这一层。
 * @invariant 槽位代数只增不减，因此已释放的 Slot_id 不会重新生效。
 *
 * @note 不可伪造性由编译器保证，不由纪律保证：构造一个 Cap 需要
 *       T::CapFactory::make 与一个 Mint_token；Mint_token 的构造函数私有，
 *       唯一友元是 Space。因此 cap 模块之外的代码无法凭空造出 Cap。
 * @see  ADR-0010
 */

#include <kernel/cap/rights.hpp>
#include <kernel/lib/core_cap.hpp>
#include <kernel/lib/core_optional.hpp>
#include <kernel/lib/types.hpp>

namespace kernel::cap {

/**
 * @brief 对象种类的枚举：7 个带权利类型加 2 个无权利类型。
 * @note 两段的划分依据参见 S3.7.2 与 S3.7.3。
 */
enum class Kind : lib::u8 {
    None = 0,
    /* 带权利 */
    Frame,
    Process,
    Channel,
    Dir,
    File,
    BlockDevice,
    CharDevice,
    /* 无权利（持有即全权） */
    AddressSpace,
    Thread,
};

inline constexpr lib::usize Slot_count = 256;

struct Slot {
    Kind       kind    = Kind::None;   // F14：以下全部带默认初始化器
    lib::u64   object  = 0;            // 对象标识（`Frame` 用物理地址）
    lib::u16   rights  = 0;            // **运行期授予的专属权利 —— 唯一真相**
    lib::u8    generic = 0;            // 通用层掩码
    lib::u16   gen     = 1;            // 代数：释放时递增，防重放
    lib::u16   src_index = 0;          // 来源槽位（0 表示铸造而非派生）
    lib::u16   src_gen   = 0;
    bool       live    = false;
};

/* ---- 纯核心（定义在 `src/cap/core_slot.cpp`；分层依据参见 F1 与 ADR-0019 §1.2）---- */

/**
 * @brief 一个槽位是否满足某次取用（运行期的那道闸门，参见 C3）。
 * @param[in] s       槽位。
 * @param[in] k       要求的对象种类。
 * @param[in] rights  要求的专属权利掩码。
 * @param[in] generic 要求的通用层掩码。
 * @return 种类相符、代数有效、且授予覆盖请求时返回 true。
 */
[[nodiscard]] bool slot_grants(Slot const& s, Kind k, lib::u16 rights, lib::u8 generic) noexcept;

/** @brief 代数是否匹配（防止用一个已释放槽位的旧 id 重放）。 */
[[nodiscard]] bool gen_matches(Slot const& s, lib::u16 gen) noexcept;

//  ---- 铸造令牌 ----
// 只有 `Space` 能构造它，因此只有 `Space` 能调用 `T::CapFactory::make`。
class Mint_token {
public:
    Mint_token(Mint_token const&)            = delete;
    Mint_token& operator=(Mint_token const&) = delete;

private:
    friend class Space;
    constexpr Mint_token() noexcept = default;
};

//  ---- 能力空间：值类型（05 §0："能力空间是每进程值对象"）----
// 内核里有一份 `constinit` 的引导空间；每个进程将来各持一份。
class Space {
public:
    /* 铸造一个新能力。`S`/`G` 编译期已知，故槽位里的授予就是它们。 */
    template <class T, lib::GenericSet G = lib::GAll, auto S = T::full()>
    [[nodiscard]] lib::Optional<lib::Cap<T, G, S>> create(lib::u64 object) noexcept
    {
        //  铸造只能落在已定义的权利范围内：否则能造出"持有 Frame::Map 之外某位"的能力。
        // 这是"划分只发生在最小授权单元"这条裁决在铸造口的守卫（参见 ADR-0006 的 R4）。
        static_assert(lib::mask_subset_of(S.mask, T::full().mask),
                      "铸造的权利必须是该类型已定义权利的子集");
        static_assert(lib::is_subset_of(G, lib::GAll),
                      "铸造的通用权利必须在 GAll 之内");

        const auto id = install(new_slot(T::kind, object, S.mask, G.mask));
        if (!id.has_value()) { return lib::Optional<lib::Cap<T, G, S>>{}; }
        return lib::Optional<lib::Cap<T, G, S>>{
            T::CapFactory::template make<G, S>(id.value(), Mint_token{})
        };
    }

    //  派生 ①：取交集（静默降级，这是运行期闸门的实现方式，参见 C3）。分配一个新槽位，
    // 并记录来源（05 §0："来源槽位须记"）。
    //
    // 两道闸门都在：
    // 编译期 —— `S2 ⊆ S`，不满足直接编译失败；
    // 运行期 —— 源槽位活着、类型相符、且 `S2 ⊆ slot.rights`。
    template <class T, lib::GenericSet G, auto S, lib::GenericSet G2, auto S2>
    [[nodiscard]] lib::Optional<lib::Cap<T, G2, S2>> derive(lib::Cap<T, G, S> const& src) noexcept
    {
        static_assert(lib::mask_subset_of(S2.mask, S.mask),
                      "C3：派生的专属权利必须是源能力的子集");
        static_assert(lib::is_subset_of(G2, G),
                      "C3：派生的通用权利必须是源能力的子集");

        if (!usable(src.id(), T::kind, S.mask, G.mask)) {
            return lib::Optional<lib::Cap<T, G2, S2>>{};
        }
        const auto id = install_from(new_slot(T::kind, object_of(src.id()), S2.mask, G2.mask),
                                     src.id());
        if (!id.has_value()) { return lib::Optional<lib::Cap<T, G2, S2>>{}; }
        return lib::Optional<lib::Cap<T, G2, S2>>{
            T::CapFactory::template make<G2, S2>(id.value(), Mint_token{})
        };
    }

    //  该槽位是否持有某项通用权利（`Duplicate`/`Transfer`）。
    // 这是机制查询，不是授权判定 —— 判不判由调用方按策略决定
    // （机制与授权的区分参见 附录 D.3 与 ADR-0016 §1.5）。
    [[nodiscard]] bool has_generic(lib::Slot_id id, lib::Generic g) const noexcept;

    //  把一个槽位移动到新槽位：新槽位得到同样的授予，源槽位作废（代数递增）。
    // 用于 C2 的途径 ③（经通道传递，参见 C2）。本函数只做搬运，
    // "要不要 `Transfer`"是调用方的策略。
    [[nodiscard]] lib::Optional<lib::Slot_id> move_to_new(lib::Slot_id src) noexcept;

    //  继承（C2 的途径 ①，参见 C2）：把本空间里所有活着的槽位复制进 `dst`。
    //
    // 不要求 `Transfer` —— 这就是 fork 继承闸门的裁决（参见 ADR-0012）：
    // `Transfer` 只闸门跨主体传递（途径 ③，见 `ipc`），继承是途径 ①。
    // 如果这里要求 `Transfer`，子进程的能力空间会是空的
    // （`06` 给 init 的槽位只有 `Duplicate` 而没有 `Transfer`），
    // 相应版本会断在"子进程什么都做不了"（参见 V10 与 V14）。
    //
    // 权利只衰减不提升：复制过去的授予与源逐位相同（不新增任何位）。
    //  继承的统计量，只用于诊断（不参与语义）：
    // copied 成功搬过去的槽位数；blocked 目标槽位已被占用而拒绝的；
    // gen_kept 目标代数与来源不同、搬过去的 Slot_id 在子进程里会失效的。
    struct Inherit_stat {
        lib::usize copied  = 0;
        lib::usize blocked = 0;
        lib::usize gen_kept = 0;
    };

    Inherit_stat inherit_into(Space& dst) const noexcept;

    /* 释放一个槽位（代数递增，旧的 `Slot_id` 立即失效）。 */
    bool release(lib::Slot_id id) noexcept;

    //  取用：核对类型、代数、运行期授予，通过则返回对象标识。
    // 这是唯一的读出口 —— 它同时兑现"无环境权威"与"不放大"这两条闸门
    // （参见 C1 与 C3）。
    template <class T, lib::GenericSet G, auto S>
    [[nodiscard]] lib::Optional<lib::u64> resolve(lib::Cap<T, G, S> const& cap) const noexcept
    {
        if (!usable(cap.id(), T::kind, S.mask, G.mask)) {
            return lib::Optional<lib::u64>{};
        }
        return lib::Optional<lib::u64>{ object_of(cap.id()) };
    }

    [[nodiscard]] lib::usize live_count() const noexcept;
    [[nodiscard]] lib::usize capacity() const noexcept { return Slot_count; }
    [[nodiscard]] bool has_object(lib::u64 object, Kind kind) const noexcept;

    //  运行期的可用性判定（槽位活着 + 代数对 + 种类对 + 授予覆盖 + 通用位覆盖）。
    // 为什么必须公开：fd 是能力的视图，中间隔了一层间接，
    // 编译期的 `static_assert` 被擦掉了，所以那一层必须自己再做一次运行期检查
    // （`sendmsg`/`recvmsg` 就是这个情形，参见 S5.3）。
    [[nodiscard]] bool usable_raw(lib::Slot_id id, Kind k, lib::u16 rights,
                                  lib::u8 generic) const noexcept;

    //  运行期的派生（fd 层只有 `Slot_id`，用不了模板版的 `derive`）。
    // 授予逐位相同，不提升。
    [[nodiscard]] lib::Optional<lib::Slot_id> duplicate_slot(lib::Slot_id src) noexcept;

    //  运行期【单调收窄】：把该槽位的专属权利与通用位改成给定掩码。
    // 为什么必须单调：能力系统的一切安全性归根到底是"权利只能变小"（参见 C3 与 ADR-0024）。
    // 放大一律拒绝，且【不改任何状态】—— 半成功的收窄比失败更糟。
    // gen 不变：收窄不是重新授予；gen 的职责是"旧编号不能读到已换主的槽位"。
    [[nodiscard]] bool narrow(lib::Slot_id id, lib::u16 rights_mask, lib::u8 generic_mask) noexcept;

    //  读回一个槽位当前的掩码，打包成一个 32 位字：低 16 位 = 专属权利，次 8 位 = 通用位。
    // 空 Optional 表示编号无效（越界 / 不活 / 代数不符）。
    [[nodiscard]] lib::Optional<lib::u32> mask_of(lib::Slot_id id) const noexcept;

    //  按内容安装一个槽位 —— 跨进程传递能力必须走这条路：
    // 槽位号只在自己进程的能力空间里有意义，所以消息里带的是内容，不是编号。
    [[nodiscard]] lib::Optional<lib::Slot_id>
    install_contents(Kind k, lib::u64 object, lib::u16 rights, lib::u8 generic) noexcept;

    //  在指定下标安装（继承用）。
    // 为什么必须保下标：fd 是能力的视图，而 fd 里存的就是槽位号，
    // 子进程若把能力装到别的下标上，它继承来的那些 fd 就全指向错的东西。
    // 保住下标，fd 表就可以原样复制给子进程。
    [[nodiscard]] bool install_at(lib::usize index, Slot s) noexcept;

    /* 该下标槽位当前存储的代数（诊断用）。 */
    [[nodiscard]] lib::u16 slot_gen(lib::usize index) const noexcept;

    /* 该下标槽位是否是活的（诊断用）。 */
    [[nodiscard]] bool is_live(lib::usize index) const noexcept;

    //  逐字写一个槽位：下标与代数都按参数来（只给继承用，它要的是镜像，
    // 而不是"新装一个能力"）。
    void put_at(lib::usize index, Slot s) noexcept;

    /* 读一个槽位的内容（发送时用）。 */
    [[nodiscard]] lib::Optional<Slot> slot_contents(lib::Slot_id id) const noexcept;

    //  原地清空（`reap` 要用）。
    // 不能用 `space = Space{}` —— 那会在栈上造一个 4 KiB 的临时对象，
    // 直接撞上 `-Wframe-larger-than=4096`（M0-13 实测）。
    void clear() noexcept;

    /**
     * @brief 仅供测试与诊断：读一份槽位副本。
     * @param[in] id 槽位编号。
     * @return 成功返回副本；无效槽位返回空。
     * @note 返回副本而不是指针：裸指针不得跨越模块接口（参见 F10）。
     */
    [[nodiscard]] lib::Optional<Slot> peek(lib::Slot_id id) const noexcept;

private:
    [[nodiscard]] Slot new_slot(Kind k, lib::u64 object, lib::u16 rights, lib::u8 generic) noexcept;
    [[nodiscard]] lib::Optional<lib::Slot_id> install(Slot s) noexcept;
    [[nodiscard]] lib::Optional<lib::Slot_id> install_from(Slot s, lib::Slot_id src) noexcept;
    [[nodiscard]] bool usable(lib::Slot_id id, Kind k, lib::u16 rights, lib::u8 generic) const noexcept;
    [[nodiscard]] lib::u64 object_of(lib::Slot_id id) const noexcept;

    Slot slots_[Slot_count]{};   // F14
};

/** @brief 引导期的能力空间：单一命名的所有者（参见 F4），定义在 `src/cap/space.cpp`。
 * `syscall` 在引导时往里铸造初始能力（附录 D.3 的第二处授权策略落点）。 */
[[nodiscard]] Space& boot_space() noexcept;

/* ============ 静态断言（参见 F2）============ */

static_assert(Slot_count == 256);
static_assert(static_cast<lib::u8>(Kind::Frame)      == 1);
static_assert(static_cast<lib::u8>(Kind::Thread)     == 9);   // 9 个对象类型（ADR-0006）
static_assert(static_cast<lib::u8>(Kind::None)       == 0);

} // namespace kernel::cap

#endif
