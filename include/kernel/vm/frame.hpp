#ifndef KERNEL_VM_FRAME_HPP
#define KERNEL_VM_FRAME_HPP

/**
 * @brief vm：`Frame` 对象类型（带权利类型之一；4 个专属权利见 ADR-0006，参见之）。
 *
 * @resp    定义帧（Frame）的专属权利集（读、写、执行、映射）、它们的全量与默认值，
 *          以及该类型的能力构造入口。
 * @nonresp 不提供"帧对象"的运行时表示：帧由物理地址标识，存在 `cap` 的槽位里
 *          （槽位的 `object` 字段存 PA）。也不分配帧 —— 那是 `phys` 的事。
 * @onfail  全是 constexpr 的集合运算，没有运行期失败路径；非法组合在编译期被拦下。
 *
 * @note `CapFactory` 的位置很关键：它在所属模块（`vm`）里，于是 `lib::Cap` 的私有构造
 *       有唯一朋友，而 `lib` 不必提到 `cap`（`lib` 不能依赖任何模块，参见 S3.2）。
 * @see S3.7.2
 */

#include <kernel/cap/space.hpp>   // vm → cap（S3.2 允许）
#include <kernel/lib/core_cap.hpp>

namespace kernel::vm {

struct Frame {
    enum class R : lib::u16 {
        Read    = 1,
        Write   = 2,
        Execute = 4,
        Map     = 8,
    };

    struct Spec {
        lib::u16 mask = 0;   // F14
    };

    static constexpr Spec full() noexcept { return Spec{ 0xF }; }

    static constexpr Spec only(R r) noexcept
    {
        return Spec{ static_cast<lib::u16>(r) };
    }

    /* 集合字面量只在模块内构造；对外只暴露 intersect（参见 ADR-0010 §2.5）。 */
    static constexpr Spec intersect(Spec a, Spec b) noexcept
    {
        return Spec{ static_cast<lib::u16>(a.mask & b.mask) };
    }

    static constexpr bool permits(Spec s, R r) noexcept
    {
        return (s.mask & static_cast<lib::u16>(r)) != 0;
    }

    /* 引导默认值：`{Read, Map}` 而非 `full()`，即最小授权（参见 ADR-0016 §1.2）。
     * 需要写帧的位置（填页表、DMA 目标）须显式衰减出 `Write`。 */
    static constexpr Spec boot_default() noexcept
    {
        return intersect(full(), Spec{ static_cast<lib::u16>(static_cast<lib::u16>(R::Read) |
                                                              static_cast<lib::u16>(R::Map)) });
    }

    /* 对象类型标识（9 个类型之一，参见 ADR-0006）。 */
    static constexpr kernel::cap::Kind kind = kernel::cap::Kind::Frame;

    /* `lib::Cap<Frame, G, S>` 的唯一构造入口。
     * 需要一个 `Mint_token` —— 而它只有 `cap::Space` 造得出，
     * 所以 `cap` 之外没有任何代码能凭空得到一个 `Cap`（编译器强制那一半见 C4，参见之）。 */
    struct CapFactory {
        template <lib::GenericSet G, auto S>
        [[nodiscard]] static constexpr lib::Cap<Frame, G, S>
        make(lib::Slot_id id, kernel::cap::Mint_token const&) noexcept
        {
            return lib::Cap<Frame, G, S>{ id };
        }
    };
};

/* ============ 纯粹性证明（参见 F2）============ */

static_assert(Frame::permits(Frame::full(), Frame::R::Read));
static_assert(Frame::permits(Frame::full(), Frame::R::Map));
static_assert(!Frame::permits(Frame::only(Frame::R::Read), Frame::R::Write));
static_assert(Frame::only(Frame::R::Write).mask == 2);

/** @brief 引导默认值：含 Read 与 Map，不含 Write */
static_assert( Frame::permits(Frame::boot_default(), Frame::R::Read));
static_assert( Frame::permits(Frame::boot_default(), Frame::R::Map));
static_assert(!Frame::permits(Frame::boot_default(), Frame::R::Write));
static_assert(!Frame::permits(Frame::boot_default(), Frame::R::Execute));
static_assert(Frame::boot_default().mask == 9);

/** @brief 派生永远不增大（参见 C3）*/
static_assert(Frame::intersect(Frame::full(), Frame::boot_default()).mask ==
              Frame::boot_default().mask);
static_assert(Frame::intersect(Frame::boot_default(), Frame::full()).mask ==
              Frame::boot_default().mask);

} // namespace kernel::vm

#endif
