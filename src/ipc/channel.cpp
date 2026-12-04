#include <kernel/ipc/channel.hpp>

/**
 * @brief 通道与管道的内核侧实现：固定槽位表、消息队列、字节环、能力随消息传递。
 *
 * @resp    通道槽位的分配与回收、消息队列的进出、字节管道环的读写、
 *          以及「把能力放进消息送出去」这个动作的实施（内容的拷贝与源槽位的消耗）。
 * @nonresp 不判断调用者有没有权使用某个通道 —— 那是能力层的判定，
 *          本文件的入口已经带上了发送方或接收方的能力空间；
 *          也不实现阻塞语义（队列满或空一律立刻返回 Would_block）。
 * @onfail  失败经 Err 返回：槽位无效、不是通道、队列满或空、附带的能力不存在、
 *          附带的能力没有 Transfer 权利。任何失败都不留下半完成的传递 ——
 *          发送方失败时它自己的槽位不动，接收方失败时消息不出队。
 *
 * @invariant 槽位表与能力槽位是两套资源，容量不同：本文件的 Max_channels 个通道槽位
 *            是全内核共享的，而每个进程的能力空间另有 256 个槽位。
 *            因此「建不出来」有两种成因，上层必须分开报：
 *            共享槽位耗尽与每进程槽位或 fd 表耗尽不是同一件事。
 * @invariant 管道与消息队列共用同一个通道结构，区别只在 mode 字段。
 * @note v1 的阻塞策略是非阻塞：队列满报 Would_block、队列空也报 Would_block，
 *       真正的阻塞需要等待者抽象与调度介入，那是后续的事。
 * @see ADR-0012
 */

namespace kernel::ipc {

void discard_attachment(Message& msg) noexcept
{
    if (msg.attachment.token != 0 && msg.attachment.discard != nullptr) {
        msg.attachment.discard(msg.attachment.token);
    }
    msg.attachment = Attachment{};
}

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

    //  ---- 字节管道模式 ----
    // 与消息队列共用同一个 Channel 能力种类 —— 管道就是一个单向通道，
    // 区别只在 mode。共用结构的好处是能力层的代码不必认识两种对象。
    u8      mode  = 0;      // 0 = 消息，1 = 字节
    u16     rpos  = 0;
    u16     wpos  = 0;
    u16     used  = 0;
    u8      bytes[Pipe_bytes]{};
};

//  单一命名的所有者：通道槽位表与分配提示位只能经本文件的接口改动。
// g_hint 存在的意义是让分配从上次成功的位置继续，避免每次都从 0 扫。
constinit Queue  g_queues[Max_channels]{};
constinit usize  g_hint = 0;

//  把一个 Slot_id 校验成「活着的通道槽位」，并取出通道下标。
// 五道检查都必要：槽位存在、活着、代数匹配、类型是通道、
// 以及槽位里记的对象编号确实指向一个活着的队列 —— 少了最后一条，
// 一个已被回收的队列会被残留的旧能力重新用起来。
[[nodiscard]] lib::Optional<usize> channel_of(kernel::cap::Space& sp, lib::Slot_id id) noexcept
{
    // peek 只做边界检查，不做存活与代数校验，所以下面必须自己来。
    const auto s = sp.peek(id);
    if (!s.has_value()) { return lib::Optional<usize>{}; }
    if (!s.value().live || s.value().gen != id.gen) { return lib::Optional<usize>{}; }
    if (s.value().kind != kernel::cap::Kind::Channel) { return lib::Optional<usize>{}; }

    const usize idx = static_cast<usize>(s.value().object);
    if (idx >= Max_channels || !g_queues[idx].live) { return lib::Optional<usize>{}; }
    return lib::Optional<usize>{ idx };
}

} // namespace

namespace {
Change_hook& change_hook() noexcept { static Change_hook hook = nullptr; return hook; }
void changed(lib::usize channel) noexcept
{
    if (change_hook() != nullptr) { change_hook()(channel); }
}
void enqueue(Queue& q, Message msg, lib::usize channel) noexcept
{
    q.slot[q.tail] = msg;
    q.tail = static_cast<u8>((q.tail + 1) % Queue_len);
    ++q.count;
    changed(channel);
}
} // namespace

bool register_change_hook(Change_hook hook) noexcept
{
    if (hook == nullptr || change_hook() != nullptr) { return false; }
    change_hook() = hook;
    return true;
}

Readiness readiness(lib::usize channel) noexcept
{
    if (channel >= Max_channels || !g_queues[channel].live) { return {}; }
    const auto& q = g_queues[channel];
    return q.mode == 1 ? Readiness{true, q.used != 0, q.used < Pipe_bytes}
                       : Readiness{true, q.count != 0, q.count < Queue_len};
}

lib::Optional<Endpoints> create(kernel::cap::Space& sp) noexcept
{
    // 从提示位起绕一圈找空槽位：找不到就是全表在用，由上层翻译成「共享资源耗尽」。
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

    //  两个端点各铸一个单向能力：发送端只有 Send，接收端只有 Recv。
    // 这样「谁在写、谁在读」由能力本身表达，不靠调用方自觉。
    // 任何一步失败都必须把队列位释放掉，否则会漏一个永远活着却无人持有的通道。
    const auto send_cap = sp.create<Channel, Channel_generic, Channel::only(Channel::R::Send)>(idx);
    if (!send_cap.has_value()) {
        g_queues[idx].live = false;
        return lib::Optional<Endpoints>{};
    }
    const auto recv_cap = sp.create<Channel, Channel_generic, Channel::only(Channel::R::Recv)>(idx);
    if (!recv_cap.has_value()) {
        // 回滚已经铸出的发送端能力：不回滚的话能力槽位会永久泄漏。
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
    // 消息模式才受队列长度限制；管道模式走字节环，由下面的分支拒绝。
    if (q.count >= Queue_len && q.mode == 0) {
        return lib::Result<lib::Unit, Err>{ lib::unexpected(Err::Would_block) };
    }

    //  管道通道不接受消息，而且必须在消耗附带能力【之前】判：否则消息被拒、
    // 能力却已经被 release 掉了。
    if (q.mode == 1) { return lib::Result<lib::Unit, Err>{ lib::unexpected(Err::Bad_handle) }; }
    Message out = msg;
    if (msg.has_cap) {
        //  跨主体传递的闸门：把能力交给其他主体需要 Transfer 权利
        // （原文在 S5.3，参见之：「`Transfer`：交给其他主体（对应 `SCM_RIGHTS`）」）。
        // 这与「从父进程继承」是两条路，继承不要求 Transfer ——
        // 若把两者混为一谈，子进程的能力空间会是空的。
        const auto s = sp.slot_contents(msg.cap);
        if (!s.has_value()) {
            return lib::Result<lib::Unit, Err>{ lib::unexpected(Err::No_such_cap) };
        }
        // 双重校验：slot_contents 已验存活与代数，这里再验授予覆盖（没有放大）。
        if (!sp.usable_raw(msg.cap, s.value().kind, s.value().rights,
                           s.value().generic)) {
            return lib::Result<lib::Unit, Err>{ lib::unexpected(Err::Bad_handle) };
        }
        if (!sp.has_generic(msg.cap, lib::Generic::Transfer)) {
            return lib::Result<lib::Unit, Err>{ lib::unexpected(Err::No_transfer) };
        }

        //  把内容带上，并在发送方这边消耗掉源槽位（与 seL4 一致的移动语义）。
        // 消耗是必须的：否则同一个能力会被两个主体同时持有，
        // 源槽位那边的代数也就失去意义。
        out.cap_kind    = s.value().kind;
        out.cap_object  = s.value().object;
        out.cap_rights  = s.value().rights;
        out.cap_generic = s.value().generic;
        (void)sp.release(msg.cap);
    }

    enqueue(q, out, idx.value());
    return lib::Result<lib::Unit, Err>{ lib::Unit{} };
}

lib::Result<Message, Err> recv_at(kernel::cap::Space& sp, lib::Slot_id ch) noexcept
{
    const auto idx = channel_of(sp, ch);
    if (!idx.has_value()) { return lib::Result<Message, Err>{ lib::unexpected(Err::Bad_handle) }; }

    auto& q = g_queues[idx.value()];
    // 空队列立刻返回 Would_block，不在这里等：阻塞需要等待者与调度介入。
    if (q.count == 0) {
        return lib::Result<Message, Err>{ lib::unexpected(Err::Would_block) };
    }

    // 先出队再铸造新槽位：顺序反过来的话，铸造失败会让消息永远留在队首。
    Message m = q.slot[q.head];
    q.slot[q.head] = Message{}; // 消息的唯一附件引用随返回值移出队列
    q.head = static_cast<u8>((q.head + 1) % Queue_len);
    --q.count;
    changed(idx.value());

    //  接收方这边按内容铸造一个新槽位 —— 这样跨进程传递才成立
    // （发送方的槽位号在接收方的空间里没有意义）。
    // 接收方槽位表满时只能报 Would_block（v1 没有「稍后重试」的机制），
    // 此时消息已经出队，是已知的取舍。
    if (m.has_cap) {
        const auto fresh = sp.install_contents(m.cap_kind, m.cap_object, m.cap_rights,
                                               m.cap_generic);
        if (!fresh.has_value()) {
            discard_attachment(m); // 已出队，槽位安装失败也必须释放消息资源
            return lib::Result<Message, Err>{ lib::unexpected(Err::Would_block) };
        }
        m.cap = fresh.value();
    }
    return lib::Result<Message, Err>{ m };
}

lib::Optional<Duplex> create_socketpair(kernel::cap::Space& sp) noexcept
{
    // 与 create 相同的槽位分配逻辑；两处都保留提示位，避免每次都从 0 扫。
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

    /* 套接字两端都能收发，所以两边都用 full()（管道才是一人一端）。 */
    const auto a = sp.create<Channel, Channel_generic, Channel::full()>(idx);
    if (!a.has_value()) { g_queues[idx].live = false; return lib::Optional<Duplex>{}; }
    const auto b = sp.create<Channel, Channel_generic, Channel::full()>(idx);
    if (!b.has_value()) {
        // 回滚第一个端点：漏掉它会让能力槽位随每次失败的调用泄漏一个。
        (void)sp.release(a.value().id());
        g_queues[idx].live = false;
        return lib::Optional<Duplex>{};
    }
    return lib::Optional<Duplex>{ Duplex{ a.value(), b.value() } };
}

void release(usize channel) noexcept
{
    if (channel >= Max_channels) { return; }
    //  原地复位，不要 g_queues[channel] = Queue{} ——
    // Queue 里有 4 KiB 的字节环，赋值会在栈上造一个同样大的临时对象，
    // 触发 `-Wframe-larger-than=4096`（M0-13 的 `cap::Space{}` 是同一类问题）。
    // 逐字段清零既避免了临时对象，也保证不会漏掉某个下标。
    auto& q = g_queues[channel];
    for (auto& msg : q.slot) { discard_attachment(msg); msg = Message{}; }
    q.live = false;
    q.head = 0;  q.tail = 0;  q.count = 0;
    q.mode = 0;  q.rpos = 0;  q.wpos = 0;  q.used = 0;
    changed(channel);
}

void release_all() noexcept
{
    for (usize i = 0; i < Max_channels; ++i) { release(i); }
    g_hint = 0;
}

//  诊断用：通道编号对外用 0xFFFF_FFFF 表示「不是通道」，
// 与合法的下标空间分开，调用方不必再用一个 bool 表达同一件事。
lib::u64 channel_of_slot(kernel::cap::Space& sp, lib::Slot_id id) noexcept
{
    const auto idx = channel_of(sp, id);
    return idx.has_value() ? static_cast<lib::u64>(idx.value()) : 0xFFFF'FFFFull;
}

//  管道 = 在普通通道上打开字节模式。
// 之所以不另造一种对象：能力层与 fd 层都不必认识两种通道，
// 而管道的单向下行语义已经由 create 铸出的两个单向能力表达。
lib::Optional<Endpoints> create_pipe(kernel::cap::Space& sp) noexcept
{
    const auto ends = create(sp);
    if (!ends.has_value()) { return lib::Optional<Endpoints>{}; }

    // 用发送端能力反查通道下标，再把模式切成字节流，并复位环指针。
    const auto idx = channel_of(sp, ends.value().send.id());
    if (!idx.has_value()) { return lib::Optional<Endpoints>{}; }
    auto& q = g_queues[idx.value()];
    q.mode = 1;
    q.rpos = 0; q.wpos = 0; q.used = 0;
    return ends;
}

lib::Result<lib::usize, Err> pipe_write(lib::usize channel, const void* src, lib::usize n) noexcept
{
    // 三重校验：下标在范围内、槽位活着、而且确实是字节模式。
    if (channel >= Max_channels || !g_queues[channel].live || g_queues[channel].mode != 1) {
        return lib::Result<lib::usize, Err>{ lib::unexpected(Err::Bad_handle) };
    }
    auto& q = g_queues[channel];
    const auto* const p = static_cast<const u8*>(src);

    // 环满即停：环本身不增长，多余的部分留给调用方稍后重试。
    lib::usize wrote = 0;
    while (wrote < n && q.used < Pipe_bytes) {
        q.bytes[q.wpos] = p[wrote];
        q.wpos = static_cast<u16>((q.wpos + 1) % Pipe_bytes);
        ++q.used;
        ++wrote;
    }
    if (wrote != 0) { changed(channel); }
    return lib::Result<lib::usize, Err>{ wrote };      // 环满时短写（POSIX 允许）
}

lib::Result<lib::usize, Err> pipe_read(lib::usize channel, void* dst, lib::usize n) noexcept
{
    if (channel >= Max_channels || !g_queues[channel].live || g_queues[channel].mode != 1) {
        return lib::Result<lib::usize, Err>{ lib::unexpected(Err::Bad_handle) };
    }
    auto& q = g_queues[channel];
    auto* const p = static_cast<u8*>(dst);

    // 读多少取多少：used 归零就是空，返回值 0 表示 EOF 语义，而不是错误。
    lib::usize got = 0;
    while (got < n && q.used > 0) {
        p[got] = q.bytes[q.rpos];
        q.rpos = static_cast<u16>((q.rpos + 1) % Pipe_bytes);
        --q.used;
        ++got;
    }
    if (got != 0) { changed(channel); }
    return lib::Result<lib::usize, Err>{ got };        // 空时返回 0，不报错
}

/* 管道里待读字节数。越界下标返回 0 而不是报错：这是给诊断与就绪判定用的。 */
lib::usize pipe_pending(lib::usize channel) noexcept
{
    return channel < Max_channels ? static_cast<lib::usize>(g_queues[channel].used) : 0;
}

//  还有多少通道槽位可用。上层据此区分「共享槽位耗尽」与「每进程资源耗尽」，
// 两者必须回不同的错误码，否则调用方无法判断该释放哪一种资源。
lib::usize channels_free() noexcept
{
    lib::usize n = 0;
    for (lib::usize i = 0; i < Max_channels; ++i) { if (!g_queues[i].live) { ++n; } }
    return n;
}

/* 队列里还有多少条消息（诊断用）。 */
lib::usize queued(lib::usize channel) noexcept
{
    return channel < Max_channels ? static_cast<usize>(g_queues[channel].count) : 0;
}

} // namespace kernel::ipc
