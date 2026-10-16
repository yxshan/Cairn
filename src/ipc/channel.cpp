#include <kernel/ipc/channel.hpp>

namespace kernel::ipc {

namespace {

using lib::u8;
using lib::u16;
using lib::usize;

struct Queue {
    Message slot[Queue_len]{};
    u8      head  = 0;      // F14
    u8      tail  = 0;
    u8      count = 0;
    bool    live  = false;

    /* ---- V13：字节管道模式 ----
     * 与消息队列**共用同一个 `Channel` 能力种类** —— 管道就是一个单向通道，
     * 区别只在 `mode`。 */
    u8      mode  = 0;      // 0 = 消息，1 = 字节
    u16     rpos  = 0;
    u16     wpos  = 0;
    u16     used  = 0;
    u8      bytes[Pipe_bytes]{};
};

/* F4 的单一命名的所有者 */
constinit Queue  g_queues[Max_channels]{};
constinit usize  g_hint = 0;

/* 把一个 `Slot_id` 校验成"活着的通道槽位"，并取出通道下标。 */
[[nodiscard]] lib::Optional<usize> channel_of(kernel::cap::Space& sp, lib::Slot_id id) noexcept
{
    const auto s = sp.peek(id);
    if (!s.has_value()) { return lib::Optional<usize>{}; }
    if (!s.value().live || s.value().gen != id.gen) { return lib::Optional<usize>{}; }
    if (s.value().kind != kernel::cap::Kind::Channel) { return lib::Optional<usize>{}; }

    const usize idx = static_cast<usize>(s.value().object);
    if (idx >= Max_channels || !g_queues[idx].live) { return lib::Optional<usize>{}; }
    return lib::Optional<usize>{ idx };
}

} // namespace

lib::Optional<Endpoints> create(kernel::cap::Space& sp) noexcept
{
    usize idx = Max_channels;
    for (usize k = 0; k < Max_channels; ++k) {
        const usize i = (g_hint + k) % Max_channels;
        if (!g_queues[i].live) { idx = i; break; }
    }
    if (idx == Max_channels) { return lib::Optional<Endpoints>{}; }

    g_queues[idx].live = true;
    g_queues[idx].head = 0;
    g_queues[idx].tail = 0;
    g_queues[idx].count = 0;
    g_hint = (idx + 1) % Max_channels;

    const auto send_cap = sp.create<Channel, Channel_generic, Channel::only(Channel::R::Send)>(idx);
    if (!send_cap.has_value()) {
        g_queues[idx].live = false;
        return lib::Optional<Endpoints>{};
    }
    const auto recv_cap = sp.create<Channel, Channel_generic, Channel::only(Channel::R::Recv)>(idx);
    if (!recv_cap.has_value()) {
        (void)sp.release(send_cap.value().id());
        g_queues[idx].live = false;
        return lib::Optional<Endpoints>{};
    }

    return lib::Optional<Endpoints>{ Endpoints{ send_cap.value(), recv_cap.value() } };
}

lib::Result<lib::Unit, Err> send_at(kernel::cap::Space& sp, lib::Slot_id ch, Message msg) noexcept
{
    const auto idx = channel_of(sp, ch);
    if (!idx.has_value()) {
        return lib::Result<lib::Unit, Err>{ lib::unexpected(Err::Bad_handle) };
    }

    auto& q = g_queues[idx.value()];
    if (q.count >= Queue_len && q.mode == 0) {
        return lib::Result<lib::Unit, Err>{ lib::unexpected(Err::Would_block) };
    }

    Message out = msg;
    if (msg.has_cap) {
        /* ★★ **ADR-0012 的闸门**：把能力交给**其他主体**需要 `Transfer`
         *    （S5.3 原文：「`Transfer`：交给其他主体（对应 `SCM_RIGHTS`）」）。
         *    这是 C2 途径 ③；与"从父进程继承"（途径 ①）是两条路，后者不要求。 */
        const auto s = sp.slot_contents(msg.cap);
        if (!s.has_value()) {
            return lib::Result<lib::Unit, Err>{ lib::unexpected(Err::No_such_cap) };
        }
        if (!sp.usable_raw(msg.cap, s.value().kind, s.value().rights,
                           s.value().generic)) {
            return lib::Result<lib::Unit, Err>{ lib::unexpected(Err::Bad_handle) };
        }
        if (!sp.has_generic(msg.cap, lib::Generic::Transfer)) {
            return lib::Result<lib::Unit, Err>{ lib::unexpected(Err::No_transfer) };
        }

        /* 把**内容**带上，并在发送方这边**消耗掉**源槽位（与 seL4 一致）。 */
        out.cap_kind    = s.value().kind;
        out.cap_object  = s.value().object;
        out.cap_rights  = s.value().rights;
        out.cap_generic = s.value().generic;
        (void)sp.release(msg.cap);
    }

    if (q.mode == 1) { return lib::Result<lib::Unit, Err>{ lib::unexpected(Err::Bad_handle) }; }
    q.slot[q.tail] = out;
    q.tail = static_cast<u8>((q.tail + 1) % Queue_len);
    ++q.count;
    return lib::Result<lib::Unit, Err>{ lib::Unit{} };
}

lib::Result<Message, Err> recv_at(kernel::cap::Space& sp, lib::Slot_id ch) noexcept
{
    const auto idx = channel_of(sp, ch);
    if (!idx.has_value()) { return lib::Result<Message, Err>{ lib::unexpected(Err::Bad_handle) }; }

    auto& q = g_queues[idx.value()];
    if (q.count == 0) {
        return lib::Result<Message, Err>{ lib::unexpected(Err::Would_block) };
    }

    Message m = q.slot[q.head];
    q.head = static_cast<u8>((q.head + 1) % Queue_len);
    --q.count;

    /* ★ **接收方**这边按内容铸造一个新槽位 —— 这样跨进程传递才成立
     *   （发送方的槽位号在接收方的空间里没有意义）。 */
    if (m.has_cap) {
        const auto fresh = sp.install_contents(m.cap_kind, m.cap_object, m.cap_rights,
                                               m.cap_generic);
        if (!fresh.has_value()) {
            return lib::Result<Message, Err>{ lib::unexpected(Err::Would_block) };
        }
        m.cap = fresh.value();
    }
    return lib::Result<Message, Err>{ m };
}

lib::Optional<Duplex> create_socketpair(kernel::cap::Space& sp) noexcept
{
    usize idx = Max_channels;
    for (usize k = 0; k < Max_channels; ++k) {
        const usize i = (g_hint + k) % Max_channels;
        if (!g_queues[i].live) { idx = i; break; }
    }
    if (idx == Max_channels) { return lib::Optional<Duplex>{}; }

    g_queues[idx].live = true;
    g_queues[idx].head = 0; g_queues[idx].tail = 0; g_queues[idx].count = 0;
    g_queues[idx].mode = 0;
    g_hint = (idx + 1) % Max_channels;

    /* 套接字两端**都能收发** ⇒ 两边都用 `full()`（管道才是一人一端） */
    const auto a = sp.create<Channel, Channel_generic, Channel::full()>(idx);
    if (!a.has_value()) { g_queues[idx].live = false; return lib::Optional<Duplex>{}; }
    const auto b = sp.create<Channel, Channel_generic, Channel::full()>(idx);
    if (!b.has_value()) {
        (void)sp.release(a.value().id());
        g_queues[idx].live = false;
        return lib::Optional<Duplex>{};
    }
    return lib::Optional<Duplex>{ Duplex{ a.value(), b.value() } };
}

void release(usize channel) noexcept
{
    if (channel >= Max_channels) { return; }
    /* **原地复位**，不要 `g_queues[channel] = Queue{}` ——
     * `Queue` 里有 4 KiB 的字节环，赋值会在栈上造一个同样大的临时对象，
     * 触发 `-Wframe-larger-than=4096`（M0-13 的 `cap::Space{}` 是同一类问题）。 */
    auto& q = g_queues[channel];
    q.live = false;
    q.head = 0;  q.tail = 0;  q.count = 0;
    q.mode = 0;  q.rpos = 0;  q.wpos = 0;  q.used = 0;
}

void release_all() noexcept
{
    for (usize i = 0; i < Max_channels; ++i) { release(i); }
    g_hint = 0;
}

lib::u64 channel_of_slot(kernel::cap::Space& sp, lib::Slot_id id) noexcept
{
    const auto idx = channel_of(sp, id);
    return idx.has_value() ? static_cast<lib::u64>(idx.value()) : 0xFFFF'FFFFull;
}

lib::Optional<Endpoints> create_pipe(kernel::cap::Space& sp) noexcept
{
    const auto ends = create(sp);
    if (!ends.has_value()) { return lib::Optional<Endpoints>{}; }

    const auto idx = channel_of(sp, ends.value().send.id());
    if (!idx.has_value()) { return lib::Optional<Endpoints>{}; }
    auto& q = g_queues[idx.value()];
    q.mode = 1;
    q.rpos = 0; q.wpos = 0; q.used = 0;
    return ends;
}

lib::Result<lib::usize, Err> pipe_write(lib::usize channel, const void* src, lib::usize n) noexcept
{
    if (channel >= Max_channels || !g_queues[channel].live || g_queues[channel].mode != 1) {
        return lib::Result<lib::usize, Err>{ lib::unexpected(Err::Bad_handle) };
    }
    auto& q = g_queues[channel];
    const auto* const p = static_cast<const u8*>(src);

    lib::usize wrote = 0;
    while (wrote < n && q.used < Pipe_bytes) {
        q.bytes[q.wpos] = p[wrote];
        q.wpos = static_cast<u16>((q.wpos + 1) % Pipe_bytes);
        ++q.used;
        ++wrote;
    }
    return lib::Result<lib::usize, Err>{ wrote };      // 环满时**短写**（POSIX 允许）
}

lib::Result<lib::usize, Err> pipe_read(lib::usize channel, void* dst, lib::usize n) noexcept
{
    if (channel >= Max_channels || !g_queues[channel].live || g_queues[channel].mode != 1) {
        return lib::Result<lib::usize, Err>{ lib::unexpected(Err::Bad_handle) };
    }
    auto& q = g_queues[channel];
    auto* const p = static_cast<u8*>(dst);

    lib::usize got = 0;
    while (got < n && q.used > 0) {
        p[got] = q.bytes[q.rpos];
        q.rpos = static_cast<u16>((q.rpos + 1) % Pipe_bytes);
        --q.used;
        ++got;
    }
    return lib::Result<lib::usize, Err>{ got };        // 空时返回 0，不报错
}

lib::usize pipe_pending(lib::usize channel) noexcept
{
    return channel < Max_channels ? static_cast<lib::usize>(g_queues[channel].used) : 0;
}

lib::usize channels_free() noexcept
{
    lib::usize n = 0;
    for (lib::usize i = 0; i < Max_channels; ++i) { if (!g_queues[i].live) { ++n; } }
    return n;
}

lib::usize queued(lib::usize channel) noexcept
{
    return channel < Max_channels ? static_cast<usize>(g_queues[channel].count) : 0;
}

} // namespace kernel::ipc
