#ifndef KERNEL_IPC_CHANNEL_HPP
#define KERNEL_IPC_CHANNEL_HPP

/* ipc：通道（V7）。**C2 途径 ③（通过通道接收）的落地。**
 *
 * 这一轮是 **ADR-0012 的裁决第一次被代码检验**：
 *   "继承**不要求** `Transfer`；`Transfer` 只闸门**跨主体传递**。"
 *   于是这里就是那个闸门：把能力放进消息送出去，需要该能力带 `Transfer`。
 *
 * 阻塞策略：v1 **非阻塞**（队列满/空报 `Would_block`）。
 *   真正的阻塞要 `lib` 的等待者抽象 + 调度介入，那是后续的事。*/

#include <kernel/cap/space.hpp>
#include <kernel/lib/core_cap.hpp>
#include <kernel/lib/core_optional.hpp>
#include <kernel/lib/core_result.hpp>
#include <kernel/lib/types.hpp>

namespace kernel::ipc {

inline constexpr lib::usize Max_channels = 16;   // ★ P0-3：管道/套接字槽位
/* ★ P0-3：环容量。16 通道 × 4 KiB = 64 KiB `.bss`（旧值 4 通道 × 4 KiB = 16 KiB）
 * —— 仍然够小，而且让 `echo | cat` 这类"写满再读"的路径不会挤在半页里。 */
inline constexpr lib::usize Pipe_bytes = 4096;
inline constexpr lib::usize Queue_len    = 4;

enum class Err : lib::u8 {
    Would_block,     // 队列满（发）或空（收）
    Bad_handle,      // 槽位无效 / 不是通道
    No_transfer,     // 附带的能力没有 `Transfer`（ADR-0012 的闸门）
    No_such_cap,     // 附带的槽位不存在
};

/* 消息：两个字的载荷 + 可选附带一个能力（槽位引用）。 */
struct Message {
    lib::u64     w0      = 0;      // F14
    lib::u64     w1      = 0;
    /* **入参**：要附带的能力（发送方空间里的源槽位）。`send_at` 会消耗它。
     * **出参/入队内容**：下面四个字段。带内容而不是槽位号，是因为
     * **槽位号只在发送方的能力空间里有意义** —— 跨进程传递必须带内容。 */
    bool         has_cap = false;
    lib::Slot_id cap{};                                    // 入参：源槽位
    kernel::cap::Kind cap_kind = kernel::cap::Kind::None;   // 出参：内容
    lib::u64     cap_object  = 0;
    lib::u16     cap_rights  = 0;
    lib::u8      cap_generic = 0;
};

/* `Channel` 对象类型（S3.7.2 的 7 个带权利类型之一）。
 * 与 `Frame` 同样的形态：权利在类型里，构造入口在所属模块。 */
struct Channel {
    enum class R : lib::u16 { Send = 1, Recv = 2 };

    struct Spec {
        lib::u16 mask = 0;   // F14
    };

    static constexpr Spec full() noexcept { return Spec{ 0x3 }; }
    static constexpr Spec only(R r) noexcept { return Spec{ static_cast<lib::u16>(r) }; }
    static constexpr Spec intersect(Spec a, Spec b) noexcept
    {
        return Spec{ static_cast<lib::u16>(a.mask & b.mask) };
    }
    static constexpr bool permits(Spec s, R r) noexcept
    {
        return (s.mask & static_cast<lib::u16>(r)) != 0;
    }

    static constexpr kernel::cap::Kind kind = kernel::cap::Kind::Channel;

    struct CapFactory {
        template <lib::GenericSet G, auto S>
        [[nodiscard]] static constexpr lib::Cap<Channel, G, S>
        make(lib::Slot_id id, kernel::cap::Mint_token const&) noexcept
        {
            return lib::Cap<Channel, G, S>{ id };
        }
    };
};

/* 端点能力的**通用权利**：`Duplicate` + `Transfer`。
 * 必须带 `Transfer` —— 否则创建者把一端交给别的执行体这一步就做不了，
 * 通道也就没用了。（这是刻意的：通道天生是"用来传递"的。） */
inline constexpr lib::GenericSet Channel_generic{
    static_cast<lib::u8>(static_cast<lib::u8>(lib::Generic::Duplicate) |
                         static_cast<lib::u8>(lib::Generic::Transfer))
};

using Send_cap = lib::Cap<Channel, Channel_generic, Channel::only(Channel::R::Send)>;
using Recv_cap = lib::Cap<Channel, Channel_generic, Channel::only(Channel::R::Recv)>;

/* ---- V13：**字节**管道 ----
 *
 * `create` 造出来的是**消息**通道（`Message` 队列）；
 * `create_pipe` 造出来的是**字节流**（一个环形缓冲）。
 * 两者共用 `Channel` 这个能力种类 —— 管道就是一个单向通道。
 * 区别记在通道自己的 `mode` 里。 */

/* 写字节；返回实际写入数（环满时可能少于 `n`）。 */
[[nodiscard]] lib::Result<lib::usize, Err>
pipe_write(lib::usize channel, const void* src, lib::usize n) noexcept;

/* 读字节；返回实际读到的数（空时返回 0，不报错）。 */
[[nodiscard]] lib::Result<lib::usize, Err>
pipe_read(lib::usize channel, void* dst, lib::usize n) noexcept;

[[nodiscard]] lib::usize pipe_pending(lib::usize channel) noexcept;

/* 一个**端点的槽位**对应的通道下标。
 * `pipe2` 要把两个 fd 指向同一个通道，而它手上只有 `Slot_id`。 */
[[nodiscard]] lib::u64 channel_of_slot(kernel::cap::Space& sp, lib::Slot_id id) noexcept;

/* 回收一个通道（把它从"活着"变成可复用）。 */
void release(lib::usize channel) noexcept;

/* 回收**全部**通道。启动自检用：那些通道是测试产物，而 `g_queues` 是**全局**的 ——
 * 不回收就会占着槽位、而且队列里可能还留着满的消息，
 * 于是后续的用户程序拿到一个"一进去就 Would_block"的通道（M0-20 实测踩到）。 */
void release_all() noexcept;

/* 一对端点。**返回的是 `Cap` 而不是 `Slot_id`** ——
 * 因为铸造令牌只有 `Space` 有，出了 `create` 就再没有人能造出 `Cap` 了。 */
struct Endpoints {
    Send_cap send{};   // F14（`Cap` 有默认构造 = **空能力**，永远无效）
    Recv_cap recv{};
};

/* 建一对端点：两端各自只有**单向**权利。 */
[[nodiscard]] lib::Optional<Endpoints> create(kernel::cap::Space& sp) noexcept;

/* 造一对**字节管道**端点：`send` 端可写、`recv` 端可读。 */
[[nodiscard]] lib::Optional<Endpoints> create_pipe(kernel::cap::Space& sp) noexcept;

/* 双向端点：两端**都能收发**（`socketpair` 的语义）。
 * 用独立的类型 —— `Endpoints` 的两端各自只有单向权利，套接字两端是 `full()`。 */
using Duplex_cap = lib::Cap<Channel, Channel_generic, Channel::full()>;
struct Duplex {
    Duplex_cap a{};   // F14
    Duplex_cap b{};
};

/* v1 只有一个队列（不是每个方向一个）—— 两端同时发会掺进同一个队列。 */
[[nodiscard]] lib::Optional<Duplex> create_socketpair(kernel::cap::Space& sp) noexcept;

/* 非模板入口。**必须声明在模板之前** —— 否则模板里的调用既不在定义点可见，
 * 也找不到 ADL（参数类型在 `cap`/`lib` 里，不在 `ipc`）。定义在 `src/ipc/channel.cpp`。 */
[[nodiscard]] lib::Result<lib::Unit, Err>
send_at(kernel::cap::Space& sp, lib::Slot_id ch, Message msg) noexcept;

[[nodiscard]] lib::Result<Message, Err>
recv_at(kernel::cap::Space& sp, lib::Slot_id ch) noexcept;

/* 发送。
 * **编译期**：这个能力的类型必须含 `Send`（`static_assert`，ADR-0010 的兑现）。
 * **运行期**：槽位活着且授予覆盖 `S`（`cap` 的 `resolve` 负责）。 */
template <lib::GenericSet G, auto S>
[[nodiscard]] lib::Result<lib::Unit, Err>
send(kernel::cap::Space& sp, lib::Cap<Channel, G, S> const& ch, Message msg) noexcept
{
    static_assert(Channel::permits(S, Channel::R::Send), "这个能力没有 Send 权利");
    return send_at(sp, ch.id(), msg);
}

template <lib::GenericSet G, auto S>
[[nodiscard]] lib::Result<Message, Err>
recv(kernel::cap::Space& sp, lib::Cap<Channel, G, S> const& ch) noexcept
{
    static_assert(Channel::permits(S, Channel::R::Recv), "这个能力没有 Recv 权利");
    return recv_at(sp, ch.id());
}

[[nodiscard]] lib::usize queued(lib::usize channel) noexcept;

/* 还空着几个通道槽位。用于把"创建失败"的原因说清楚：
 * `Max_channels` 用完与"进程 fd 表满"是两件不同的事，回同一个 errno 就是静默。 */
[[nodiscard]] lib::usize channels_free() noexcept;

} // namespace kernel::ipc

#endif
