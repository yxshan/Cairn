#ifndef KERNEL_IPC_CHANNEL_HPP
#define KERNEL_IPC_CHANNEL_HPP

/**
 * @brief ipc：通道 —— 同机执行体之间的消息与字节管道。
 *
 * @resp    通道的创建（消息对、字节管道对、双向 socketpair）、发送与接收、
 *          附带能力的跨主体传递、环形缓冲的读写与回收。
 * @nonresp 不决定"谁能用这个通道"：授权靠能力（`Send`/`Recv` 两种权利），本模块只按
 *          权利放行。也不实现阻塞 —— 队列满或空一律立刻返回 `Would_block`，
 *          等待与唤醒经通知钩子交给组合根与调度器。
 * @onfail  失败返回 `Err`（`Would_block` / `Bad_handle` / `No_transfer` /
 *          `No_such_cap`），由调用方翻译成 errno。本模块不 panic。
 *
 * @note 这里是把能力经通道送出去的闸门（C2 的途径 ③，参见 V7）：
 *       "继承不要求 `Transfer`，`Transfer` 只闸门跨主体传递"，于是把能力放进消息
 *       送出去，需要该能力带 `Transfer`（参见 ADR-0012）。
 * @warning 附带给出的能力若没有 `Transfer`，整个发送失败（`No_transfer`），
 *          而不是"把消息发出去、把能力悄悄丢掉"。
 */

#include <kernel/cap/space.hpp>
#include <kernel/lib/core_cap.hpp>
#include <kernel/lib/core_optional.hpp>
#include <kernel/lib/core_result.hpp>
#include <kernel/lib/types.hpp>

namespace kernel::ipc {

/** @brief 状态变化仅通知；组合根据此唤醒，不允许回调重入通道操作。 */
using Change_hook = void (*)(lib::usize);
[[nodiscard]] bool register_change_hook(Change_hook hook) noexcept;
struct Readiness { bool valid = false; bool readable = false; bool writable = false; };
/** @brief 无副作用快照；授权必须由调用方先校验，不能据此创建句柄。 */
[[nodiscard]] Readiness readiness(lib::usize channel) noexcept;

inline constexpr lib::usize Max_channels = 16;   // 管道/套接字槽位（参见 P0-3）
/**
 * @brief 环容量：每个通道的字节缓冲大小（参见 P0-3）。
 *
 * 16 通道 × 4 KiB = 64 KiB `.bss`（旧值 4 通道 × 4 KiB = 16 KiB）——
 * 仍然够小，而且让 `echo | cat` 这类"写满再读"的路径不会挤在半页里。
 */
inline constexpr lib::usize Pipe_bytes = 4096;
inline constexpr lib::usize Queue_len    = 4;

enum class Err : lib::u8 {
    Would_block,     // 队列满（发）或空（收）
    Bad_handle,      // 槽位无效 / 不是通道
    No_transfer,     // 附带的能力没有 `Transfer`（参见 ADR-0012 的闸门）
    No_such_cap,     // 附带的槽位不存在
};

/**
 * @brief 消息：两个字的载荷，外加可选附带的一个能力。
 *
 * @invariant 入参侧只有一个字段（`cap`，发送方空间里的源槽位），出参侧是
 *            `cap_kind`/`cap_object`/`cap_rights`/`cap_generic` 四个内容字段。
 *            带内容而不是带槽位号，因为槽位号只在发送方的能力空间里有意义。
 */
/** @brief 消息携带的内核资源引用；成功发送后归队列，成功接收后归调用方。
 * @note token 对 ipc 不透明，discard 由资源所有者提供；失败发送不消费附件。
 */
struct Attachment {
    lib::u64 token = 0;
    void (*discard)(lib::u64) noexcept = nullptr;
};

struct Message {
    lib::u64     w0      = 0;      // F14
    lib::u64     w1      = 0;
    //  有效载荷的字节数（1 到 16）。`sendmsg`/`recvmsg` 的返回值是它，不是 `w0` ——
    // 返回 `w0` 会把消息内容当长度：内容为 0 时报 0，首字节高位为 1 时被当成负错误码。
    lib::u64     len     = 0;
    //  入参：要附带的能力（发送方空间里的源槽位）。`send_at` 会消耗它。
    // 出参/入队内容：下面四个字段。带内容而不是槽位号，是因为
    // 槽位号只在发送方的能力空间里有意义 —— 跨进程传递必须带内容。
    bool         has_cap = false;
    lib::Slot_id cap{};                                    // 入参：源槽位
    kernel::cap::Kind cap_kind = kernel::cap::Kind::None;   // 出参：内容
    lib::u64     cap_object  = 0;
    lib::u16     cap_rights  = 0;
    lib::u8      cap_generic = 0;
    Attachment   attachment{};
};

/// @brief 丢弃并清空一份消息附件；不处理安装到能力空间的槽位。
void discard_attachment(Message& msg) noexcept;

/** @brief `Channel` 对象类型（带权利类型之一，参见 S3.7.2）。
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

/** @brief 端点能力的通用权利：`Duplicate` + `Transfer`。
 * 必须带 `Transfer` —— 否则创建者把一端交给别的执行体这一步就做不了，
 * 通道也就没用了。（这是刻意的：通道天生是"用来传递"的。） */
inline constexpr lib::GenericSet Channel_generic{
    static_cast<lib::u8>(static_cast<lib::u8>(lib::Generic::Duplicate) |
                         static_cast<lib::u8>(lib::Generic::Transfer))
};

using Send_cap = lib::Cap<Channel, Channel_generic, Channel::only(Channel::R::Send)>;
using Recv_cap = lib::Cap<Channel, Channel_generic, Channel::only(Channel::R::Recv)>;

//  ---- 字节管道（参见 V13）----
//
// `create` 造出来的是消息通道（`Message` 队列）；
// `create_pipe` 造出来的是字节流（一个环形缓冲）。
// 两者共用 `Channel` 这个能力种类 —— 管道就是一个单向通道。
// 区别记在通道自己的 `mode` 里。

/**
 * @brief 往管道里写字节。
 * @param[in] channel 通道下标。
 * @param[in] src     源缓冲。
 * @param[in] n       想写的字节数。
 * @return 实际写入的字节数；环满时可能少于 `n`，此时不是错误。
 * @note 只写一部分也算成功：调用方必须按返回值推进自己的游标，
 *       不能假定"要么全写要么全不写"。
 */
[[nodiscard]] lib::Result<lib::usize, Err>
pipe_write(lib::usize channel, const void* src, lib::usize n) noexcept;

/**
 * @brief 从管道里读字节。
 * @param[in]  channel 通道下标。
 * @param[out] dst     目标缓冲。
 * @param[in]  n       最多读多少字节。
 * @return 实际读到的字节数；空管道返回 0 而不是错误。
 * @note 与 POSIX 的 `read` 一致：返回 0 只表示"此刻没有数据"，
 *       调用方不能把它当成 EOF 或失败。
 */
[[nodiscard]] lib::Result<lib::usize, Err>
pipe_read(lib::usize channel, void* dst, lib::usize n) noexcept;

/**
 * @brief 管道里当前可读的字节数。
 * @return 待读字节数（不消费数据）。
 */
[[nodiscard]] lib::usize pipe_pending(lib::usize channel) noexcept;

/** @brief 一个端点的槽位对应的通道下标。
 * `pipe2` 要把两个 fd 指向同一个通道，而它手上只有 `Slot_id`。 */
[[nodiscard]] lib::u64 channel_of_slot(kernel::cap::Space& sp, lib::Slot_id id) noexcept;

/** @brief 回收一个通道（把它从"活着"变成可复用）。 */
void release(lib::usize channel) noexcept;

/** @brief 回收全部通道。启动自检用：那些通道是测试产物，而 `g_queues` 是全局的 ——
 * 不回收就会占着槽位、而且队列里可能还留着满的消息，
 * 于是后续的用户程序拿到一个"一进去就 Would_block"的通道（M0-20 实测踩到）。 */
void release_all() noexcept;

/** @brief 一对端点。返回的是 `Cap` 而不是 `Slot_id` ——
 * 因为铸造令牌只有 `Space` 有，出了 `create` 就再没有人能造出 `Cap` 了。
 * @invariant `Cap` 的默认构造是空能力、永远无效，所以"还没有端点"用默认值表示，
 *            不需要额外的 valid 标志。 */
struct Endpoints {
    Send_cap send{};   // F14（`Cap` 有默认构造 = **空能力**，永远无效）
    Recv_cap recv{};
};

/** @brief 建一对端点：两端各自只有单向权利。 */
[[nodiscard]] lib::Optional<Endpoints> create(kernel::cap::Space& sp) noexcept;

/** @brief 造一对字节管道端点：`send` 端可写、`recv` 端可读。 */
[[nodiscard]] lib::Optional<Endpoints> create_pipe(kernel::cap::Space& sp) noexcept;

/** @brief 双向端点：两端都能收发（`socketpair` 的语义）。
 * @invariant 两端都是 `full()`：套接字的两端没有方向之分，
 *            这与 `Endpoints` 各持单向权利的形状刻意不同。
 * 用独立的类型 —— `Endpoints` 的两端各自只有单向权利，套接字两端是 `full()`。 */
using Duplex_cap = lib::Cap<Channel, Channel_generic, Channel::full()>;
struct Duplex {
    Duplex_cap a{};   // F14
    Duplex_cap b{};
};

/** @brief v1 只有一个队列（不是每个方向一个）—— 两端同时发会掺进同一个队列。 */
[[nodiscard]] lib::Optional<Duplex> create_socketpair(kernel::cap::Space& sp) noexcept;

/** @brief 非模板入口。必须声明在模板之前 —— 否则模板里的调用既不在定义点可见，
 * 也找不到 ADL（参数类型在 `cap`/`lib` 里，不在 `ipc`）。定义在 `src/ipc/channel.cpp`。 */
[[nodiscard]] lib::Result<lib::Unit, Err>
send_at(kernel::cap::Space& sp, lib::Slot_id ch, Message msg) noexcept;

/**
 * @brief 从通道接收一条消息（非模板入口，为什么必须这样声明见上一条）。
 * @param[in] sp 接收方的能力空间：附带的能力会被装进这里。
 * @param[in] ch 通道端点的槽位。
 * @return 成功返回消息；队列空返回 `Would_block`。
 * @post 成功时附带的能力已经安装在 `sp` 里，`cap` 字段是它在本空间里的槽位号 ——
 *       调用方不要把这个编号当成发送方的编号。
 */
[[nodiscard]] lib::Result<Message, Err>
recv_at(kernel::cap::Space& sp, lib::Slot_id ch) noexcept;

/** @brief 发送。
 * 编译期：这个能力的类型必须含 `Send`（`static_assert`；兑现的是 ADR-0010，参见之）。
 * 运行期：槽位活着且授予覆盖 `S`（`cap` 的 `resolve` 负责）。 */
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

/**
 * @brief 消息通道里已入队、尚未被接收的消息条数。
 * @return 队列长度（0 表示空）。
 */
[[nodiscard]] lib::usize queued(lib::usize channel) noexcept;

/** @brief 还空着几个通道槽位。用于把"创建失败"的原因说清楚：
 * `Max_channels` 用完与"进程 fd 表满"是两件不同的事，回同一个 errno 就是静默。 */
[[nodiscard]] lib::usize channels_free() noexcept;

} // namespace kernel::ipc

#endif
