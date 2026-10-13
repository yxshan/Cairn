#ifndef KERNEL_VM_FRAME_HPP
#define KERNEL_VM_FRAME_HPP

/* vm：`Frame` 对象类型（S3.7.2 的 7 个带权利类型之一；ADR-0006 给了 4 个专属权利）。
 *
 * 本文件只定义**类型**：`Frame` 的实例由"物理地址"标识，存在 `cap` 的槽位里
 * （槽位的 `object` 字段存 PA）。所以这里没有"帧对象"的运行时表示 ——
 * 有的只是类型层面的权利集与构造入口。
 *
 * `CapFactory` 的位置很关键：它在**所属模块**（`vm`）里，
 * 于是 `lib::Cap` 的私有构造有唯一朋友，而 `lib` 不必提到 `cap`（S3.2 的 `lib → cap ✗`）。*/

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

    /* 集合字面量只在模块内构造；对外只暴露 intersect（ADR-0010 §2.5）。 */
    static constexpr Spec intersect(Spec a, Spec b) noexcept
    {
        return Spec{ static_cast<lib::u16>(a.mask & b.mask) };
    }

    static constexpr bool permits(Spec s, R r) noexcept
    {
        return (s.mask & static_cast<lib::u16>(r)) != 0;
    }

    /* 引导默认值（ADR-0016 §1.2）：`{Read, Map}` 而非 `full()` —— 最小授权。
     * 需要写帧的位置（填页表、DMA 目标）须显式衰减出 `Write`。 */
    static constexpr Spec boot_default() noexcept
    {
        return intersect(full(), Spec{ static_cast<lib::u16>(static_cast<lib::u16>(R::Read) |
                                                              static_cast<lib::u16>(R::Map)) });
    }

    /* 对象类型标识（ADR-0006 的 9 个类型之一）。 */
    static constexpr kernel::cap::Kind kind = kernel::cap::Kind::Frame;

    /* `lib::Cap<Frame, G, S>` 的**唯一**构造入口。
     * 需要一个 `Mint_token` —— 而它只有 `cap::Space` 造得出，
     * 所以 `cap` 之外没有任何代码能凭空得到一个 `Cap`（C4 的编译器强制部分）。 */
    struct CapFactory {
        template <lib::GenericSet G, auto S>
        [[nodiscard]] static constexpr lib::Cap<Frame, G, S>
        make(lib::Slot_id id, kernel::cap::Mint_token const&) noexcept
        {
            return lib::Cap<Frame, G, S>{ id };
        }
    };
};

/* ================= F2 ================= */

static_assert(Frame::permits(Frame::full(), Frame::R::Read));
static_assert(Frame::permits(Frame::full(), Frame::R::Map));
static_assert(!Frame::permits(Frame::only(Frame::R::Read), Frame::R::Write));
static_assert(Frame::only(Frame::R::Write).mask == 2);

/* 引导默认值：含 Read 与 Map，不含 Write */
static_assert( Frame::permits(Frame::boot_default(), Frame::R::Read));
static_assert( Frame::permits(Frame::boot_default(), Frame::R::Map));
static_assert(!Frame::permits(Frame::boot_default(), Frame::R::Write));
static_assert(!Frame::permits(Frame::boot_default(), Frame::R::Execute));
static_assert(Frame::boot_default().mask == 9);

/* C3：派生永远不增大 */
static_assert(Frame::intersect(Frame::full(), Frame::boot_default()).mask ==
              Frame::boot_default().mask);
static_assert(Frame::intersect(Frame::boot_default(), Frame::full()).mask ==
              Frame::boot_default().mask);

} // namespace kernel::vm

#endif
