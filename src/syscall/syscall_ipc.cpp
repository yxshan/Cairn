/**
 * @brief ipc 子系统的 syscall 实现（管道、套接字对、消息与 fd 传递）。
 * @resp   实现 pipe2 / socketpair / sendmsg / recvmsg 的语义、错误码与 fd 传递。
 * @nonresp 不做分派 —— 分表调度仍留在 `syscall.cpp` 的 `on_user_ecall` 里。
 * @onfail 语义不符时由 b3 的系统调用判据与 `make test` 报红，不降级为警告。
 * @note   单独成文件是为了消掉 `syscall.cpp` 的 Divergent Change（一个文件因多种无关原因被改）。
 */
#include "syscall_internal.hpp"

namespace kernel::syscall {

[[nodiscard]] bool channel_has_writer(proc::Pid me, lib::u64 fd, lib::u64 ch) noexcept
{
    for (lib::u64 p = 1; p <= proc::Max_procs; ++p) {
        const auto pid = static_cast<proc::Pid>(p);
        const auto snap = proc::get(pid);
        if (!snap.has_value() || snap.value().state != proc::State::Live) { continue; }
        auto& sp = proc::space_of(pid);
        for (lib::u64 k = 0; k < proc::Max_fds; ++k) {
            if (pid == me && k == fd) { continue; }
            const auto x = proc::fd_get(pid, k);
            if (!x.has_value() || !x.value().used) { continue; }
            if (x.value().kind != proc::Fd_kind_channel) { continue; }
            if (x.value().object != ch) { continue; }
            if (sp.usable_raw(x.value().cap, cap::Kind::Channel,
                              static_cast<lib::u16>(ipc::Channel::R::Send),
                              0)) { return true; }
        }
    }
    return false;
}


[[nodiscard]] bool channel_has_reader(proc::Pid me, lib::u64 fd, lib::u64 ch) noexcept
{
    for (lib::u64 p = 1; p <= proc::Max_procs; ++p) {
        const auto pid = static_cast<proc::Pid>(p);
        const auto snap = proc::get(pid);
        if (!snap.has_value() || snap.value().state != proc::State::Live) { continue; }
        auto& sp = proc::space_of(pid);
        for (lib::u64 k = 0; k < proc::Max_fds; ++k) {
            if (pid == me && k == fd) { continue; }
            const auto x = proc::fd_get(pid, k);
            if (!x.has_value() || !x.value().used) { continue; }
            if (x.value().kind != proc::Fd_kind_channel) { continue; }
            if (x.value().object != ch) { continue; }
            if (sp.usable_raw(x.value().cap, cap::Kind::Channel,
                              static_cast<lib::u16>(ipc::Channel::R::Recv),
                              0)) { return true; }
        }
    }
    return false;
}


[[nodiscard]] lib::i64 channel_full_errno(const char* what) noexcept
{
    if (ipc::channels_free() == 0) {
        // 两个 errno 都留日志：看不到日志时，"通道表满"与"fd 表满"长得一模一样。
        lib::kprintf("[m0] %s: 通道表满（Max_channels=%u 个槽位全在用）⇒ -ENFILE(-23)\n",
                     what, static_cast<unsigned long>(ipc::Max_channels));
        return -23;                                                  // -ENFILE
    }
    lib::kprintf("[m0] %s: 通道创建失败（仍有空槽位，见 cap::Space 的槽位上限）⇒ -EMFILE(-24)\n",
                 what);
    return -24;                                                      // -EMFILE
}


[[nodiscard]] Two_fds find_two_free_fds(proc::Pid me) noexcept
{
    Two_fds out{};
    for (lib::u64 k = 3; k < proc::Max_fds && !out.ok(); ++k) {
        const auto d = proc::fd_get(me, k);
        if (d.has_value() && !d.value().used) {
            if (out.a == 0) { out.a = k; } else { out.b = k; }
        }
    }
    return out;
}


[[nodiscard]] lib::i64 do_socketpair(lib::u64 a3) noexcept
{
    /* socketpair(domain, type, protocol, sv[2]) —— v1 忽略前三个参数 */
    const auto me = proc::current();
    // 同 pipe2：校验必须在分配之前（参见 docs/v1/调研-管道端能力.md）。
    if (!vm::user_ok(a3, sizeof(lib::u32) * 2, true)) {
        return static_cast<lib::i64>(-14);                              // -EFAULT
    }

    //  顺序同 pipe2：先找空 fd，再建通道。反过来的话，fd 表满时那条刚造好的
    // 通道没有任何 fd 指着它，永远回收不掉（close 是唯一的回收路径），
    // 于是失败一次就永久吃掉一个通道槽位。
    const Two_fds fds = find_two_free_fds(me);
    if (!fds.ok()) {
        lib::kprintf("[m0] socketpair: 本进程 fd 表没有两个空位（Max_fds=%u）⇒ -EMFILE(-24)\n",
                     static_cast<unsigned long>(proc::Max_fds));
        return static_cast<lib::i64>(-24);
    }

    const auto ends = ipc::create_socketpair(proc::space_of(me));
    if (!ends.has_value()) {
        return static_cast<lib::i64>(channel_full_errno("socketpair"));
    }
    const lib::u64 fd_a = fds.a;
    const lib::u64 fd_b = fds.b;
    const lib::u64 ch = ipc::channel_of_slot(proc::space_of(me), ends.value().a.id());
    proc::File_desc da{};
    da.used = true; da.kind = 2; da.object = ch; da.cap = ends.value().a.id();
    proc::fd_set(me, fd_a, da);
    proc::File_desc db{};
    db.used = true; db.kind = 2; db.object = ch; db.cap = ends.value().b.id();
    proc::fd_set(me, fd_b, db);

    const lib::u32 sv[2] = { static_cast<lib::u32>(fd_a), static_cast<lib::u32>(fd_b) };
    /* copy_to_user 是 void —— 它没有失败通道，这是有意的：
     * 上面那条 user_ok 已经把整段范围验过，所以这里不可能 fault。
     * 因此不要给这里加返回值检查（加了只能得到假的分支）。 */
    arch::copy_to_user(a3, sv, sizeof(sv));
    return 0;
}


[[nodiscard]] lib::i64 pipe2_install(proc::Pid me, lib::u64 fd_r, lib::u64 fd_w) noexcept
{
    const auto ends = ipc::create_pipe(proc::space_of(me));
    if (!ends.has_value()) { return static_cast<lib::i64>(channel_full_errno("pipe2")); }

    if (!ends.has_value()) { return static_cast<lib::i64>(channel_full_errno("pipe2")); }

    /* 读端 = `recv` 那一边；写端 = `send` 那一边（管道是单向通道） */
    proc::File_desc dr{};
    dr.used = true; dr.kind = 2; dr.cap = ends.value().recv.id();
    dr.object = ipc::channel_of_slot(proc::space_of(me), ends.value().recv.id());
    proc::fd_set(me, fd_r, dr);

    proc::File_desc dw{};
    dw.used = true; dw.kind = 2; dw.cap = ends.value().send.id();
    dw.object = dr.object;                       // 两端指向同一个通道
    proc::fd_set(me, fd_w, dw);
    return static_cast<lib::i64>(0);
}


[[nodiscard]] lib::i64 do_pipe2(lib::u64 a0) noexcept
{
    //  `pipe2(fds, flags)` —— `fds` 是用户内存里的 int[2]。
    // v1 忽略 flags（没有 O_NONBLOCK / O_CLOEXEC 的语义）。
    //
    // 顺序有意是"先占 fd，再造通道"：反过来的话，fd 表满时那条刚造好的
    // 通道没有任何 fd 指着它  永远回收不掉（`close` 是唯一的回收路径），
    // 于是失败一次就永久吃掉一个通道槽位。
    const auto me = proc::current();
    const Two_fds fds = find_two_free_fds(me);
    if (!fds.ok()) {
        lib::kprintf("[m0] pipe2: 本进程 fd 表没有两个空位（Max_fds=%u）⇒ -EMFILE(-24)\n",
                     static_cast<unsigned long>(proc::Max_fds));
        return static_cast<lib::i64>(-24);
    }
    const lib::u64 fd_r = fds.a;
    const lib::u64 fd_w = fds.b;

    /* user_ok 必须在【分配任何资源之前】：放到 fd_set 之后的话，指针一非法就回 -EFAULT，
     * 而两个 fd 与两个通道端已经装上表了 —— 调用方连号都不知道，泄漏无从回收。
     * 只修顺序：copy_to_user 是 void，它没有失败通道（见下面的说明）。
     * （参见 docs/v1/调研-管道端能力.md） */
    if (!vm::user_ok(a0, sizeof(lib::u32) * 2, true)) {
        return static_cast<lib::i64>(-14);                  // -EFAULT
    }

    const lib::i64 pc = pipe2_install(me, fd_r, fd_w);
    if (pc != 0) { return pc; }

    const lib::u32 pair[2] = { static_cast<lib::u32>(fd_r), static_cast<lib::u32>(fd_w) };
    /* copy_to_user 是 void —— 它没有失败通道，这是有意的：
     * 上面那条 user_ok 已经把【整段】范围验过，所以这里不可能 fault。
     * 因此不要给这里加返回值检查（加了只能得到假的分支）。 */
    arch::copy_to_user(a0, pair, sizeof(pair));
    return 0;
}


[[nodiscard]] lib::Optional<Sendmsg_hdr> sendmsg_read_hdr(lib::u64 a1) noexcept
{
    if (!vm::user_ok(a1, 56, false)) { return lib::Optional<Sendmsg_hdr>{}; }
    lib::u8 hdr[56]{};
    arch::copy_from_user(hdr, a1, sizeof(hdr));
    Sendmsg_hdr h{};
    h.iov_ptr = rd_le64(hdr + 16);
    h.iov_cnt = rd_le64(hdr + 24);
    h.ctl_ptr = rd_le64(hdr + 32);
    h.ctl_len = rd_le64(hdr + 40);
    return lib::Optional<Sendmsg_hdr>{h};
}


[[nodiscard]] lib::i64 sendmsg_fill_iov(const Sendmsg_hdr& h, ipc::Message& msg) noexcept
{
    if (h.iov_cnt > 0 && h.iov_ptr != 0 && vm::user_ok(h.iov_ptr, 16, false)) {
        lib::u8 iov[16]{};
        arch::copy_from_user(iov, h.iov_ptr, sizeof(iov));
        const lib::u64 base = rd_le64(iov + 0);
        const lib::u64 len  = rd_le64(iov + 8);
        const lib::u64 n = (len < 16) ? len : 16;
        lib::u8 tmp[16]{};
        if (n > 0 && !vm::user_ok(base, n, false)) { return static_cast<lib::i64>(-14); }
        arch::copy_from_user(tmp, base, n);
        msg.w0 = rd_le64(tmp);
        if (n > 8) { msg.w1 = rd_le64(tmp + 8); }
        msg.len = n;
    }
    return static_cast<lib::i64>(0);
}


[[nodiscard]] lib::i64 sendmsg_one_fd(proc::Pid me, lib::u32 fd, ipc::Message& msg) noexcept
{
    const auto pd = proc::fd_get(me, fd);
    if (!pd.has_value() || !pd.value().used) { return static_cast<lib::i64>(-9); }   // -EBADF
    // 控制台没有能力对象，所以没有东西可传：不能拿空的 `Slot_id` 去复制。
    if (!fd_has_cap(pd.value())) { return static_cast<lib::i64>(-9); }
    // 复制一份再送：POSIX 的 `SCM_RIGHTS` 是复制语义（发送方保留自己的
    // fd），而 `ipc::send_at` 会消耗送出去的那一份。
    const auto copy = proc::space_of(me).duplicate_slot(pd.value().cap);
    if (!copy.has_value()) { return static_cast<lib::i64>(-9); }
    msg.has_cap = true;
    msg.cap = copy.value();
    if (pd.value().ofd != 0) {
        proc::ofd_retain(pd.value().ofd);
        msg.attachment = ipc::Attachment{ pd.value().ofd, &proc::ofd_release };
    }
    return static_cast<lib::i64>(0);
}


[[nodiscard]] lib::i64 sendmsg_take_ctrl(proc::Pid me, const Sendmsg_hdr& h,
                                                ipc::Message& msg) noexcept
{
    if (h.ctl_len < 20 || h.ctl_ptr == 0 || !vm::user_ok(h.ctl_ptr, 20, false)) {
        return static_cast<lib::i64>(0);
    }
    //  校验多少就只拷多少：cmsghdr 16 字节加一个 fd 4 字节，正好 20。
    // 以前校验 20 却拷 32 —— 控制块贴在映射页末尾时，内核会跨到未映射页缺页。
    // （参见 docs/v1/代码审计-待修复问题-2026-12-04.md 第 1 条）
    lib::u8 ctl[20]{};
    arch::copy_from_user(ctl, h.ctl_ptr, sizeof(ctl));
    if (rd_le64(ctl + 0) < 20 || rd_le32(ctl + 8) != 1 /*SOL_SOCKET*/ ||
        rd_le32(ctl + 12) != 1 /*SCM_RIGHTS*/) {
        return static_cast<lib::i64>(0);
    }
    return sendmsg_one_fd(me, rd_le32(ctl + 16), msg);
}


[[nodiscard]] static lib::i64 sendmsg_error(ipc::Err error) noexcept
{
    switch (error) {
    case ipc::Err::Would_block: return static_cast<lib::i64>(-11);   // -EAGAIN：重试有意义
    case ipc::Err::No_transfer: return static_cast<lib::i64>(-1);    // -EPERM：能力层拒绝
    case ipc::Err::Bad_handle:  return static_cast<lib::i64>(-9);    // -EBADF：这个 fd 不能发
    case ipc::Err::No_such_cap: return static_cast<lib::i64>(-9);    // -EBADF：附带的能力不存在
    }
    return static_cast<lib::i64>(-1);
}

[[nodiscard]] lib::i64 do_sendmsg(lib::u64 a0, lib::u64 a1) noexcept
{
    /* sendmsg(sockfd, msghdr*, flags) —— v1 只认第一个 iovec 与一个 SCM_RIGHTS fd */
    const auto me = proc::current();
    const auto d = proc::fd_get(me, a0);
    if (!d.has_value() || !d.value().used || d.value().kind != 2) {
        return static_cast<lib::i64>(-9);                           // -EBADF
    }

    const auto h = sendmsg_read_hdr(a1);
    if (!h.has_value()) { return static_cast<lib::i64>(-14); }

    ipc::Message msg{};
    const lib::i64 f = sendmsg_fill_iov(h.value(), msg);
    if (f != 0) { return f; }
    const lib::i64 c = sendmsg_take_ctrl(me, h.value(), msg);
    if (c != 0) { return c; }

    const auto r = ipc::send_at(proc::space_of(me), d.value().cap, msg);
    if (r.has_value()) { return static_cast<lib::i64>(msg.len); }

    //  失败时把临时副本还回去：send_at 在闸门拒绝（队列满、缺 Transfer、句柄坏）
    // 时不消耗它，不还的话每失败一次就漏掉一个能力槽。
    // （参见 docs/v1/代码审计-待修复问题-2026-12-04.md 第 5 条）
    if (msg.has_cap) { (void)proc::space_of(me).release(msg.cap); }
    ipc::discard_attachment(msg);

    return sendmsg_error(r.error());
}


[[nodiscard]] lib::Optional<Recvmsg_out> recvmsg_read_hdr(lib::u64 a1) noexcept
{
    if (!vm::user_ok(a1, 56, false)) { return lib::Optional<Recvmsg_out>{}; }
    lib::u8 hdr[56]{};
    arch::copy_from_user(hdr, a1, sizeof(hdr));
    Recvmsg_out o{};
    o.iov_ptr = rd_le64(hdr + 16);
    o.iov_cnt = rd_le64(hdr + 24);
    o.ctl_ptr = rd_le64(hdr + 32);
    return lib::Optional<Recvmsg_out>{o};
}


/* 把消息写进用户给的第一段接收向量，返回实际写入的字节数（负值是错误）。
 *
 * 只写 min(消息有效长度, 那段向量的长度)：无视接收向量长度会写坏缓冲后面的数据，
 * 缓冲更短时还会因为校验 16 字节而误报错误。多出来的字节按流式语义丢弃 ——
 * 返回的是实际写进去的数量，调用方据此知道拿到多少。
 * （参见 docs/v1/代码审计-待修复问题-2026-12-04.md 第 2 条） */
/* recvmsg 的【出队前】校验：所有可能在出队之后失败的用户输出，先在这里验掉。
 *
 * 为什么必须在校验前移：recv_at 一出队就没有回滚路径（v1 没有把消息放回队列的
 * API）。出队之后才发现指针坏、或者 fd 表满装不下能力，消息就已经丢了。
 * （参见 docs/v1/代码审计-待修复问题-2026-12-04.md 第 6 条） */
[[nodiscard]] lib::i64 recvmsg_precheck(const Recvmsg_out& o) noexcept
{
    //  载荷最多 16 字节（sendmsg 那边按 min(len,16) 取），所以只验这么多。
    if (o.iov_cnt > 0 && o.iov_ptr != 0) {
        if (!vm::user_ok(o.iov_ptr, 16, false)) { return static_cast<lib::i64>(-14); }
        lib::u8 iov[16]{};
        arch::copy_from_user(iov, o.iov_ptr, sizeof(iov));
        const lib::u64 base = rd_le64(iov + 0);
        const lib::u64 room = rd_le64(iov + 8);
        const lib::u64 n = (room < 16) ? room : 16;
        if (n > 0 && !vm::user_ok(base, n, true)) { return static_cast<lib::i64>(-14); }
    }
    //  只有给了控制缓冲才可能装能力；装的时候要往回写 20 字节。
    if (o.ctl_ptr != 0 && !vm::user_ok(o.ctl_ptr, 20, true)) {
        return static_cast<lib::i64>(-14);
    }
    return static_cast<lib::i64>(0);
}


/* fd 表里还有没有空位（3 之后）。给 recvmsg 的出队前检查用：
 * 消息可能带一个能力过来，装它要一个空 fd；表满就在出队前拒，消息不会丢。 */
[[nodiscard]] bool fd_slot_available(proc::Pid me) noexcept
{
    for (lib::u64 k = 3; k < proc::Max_fds; ++k) {
        const auto x = proc::fd_get(me, k);
        if (x.has_value() && !x.value().used) { return true; }
    }
    return false;
}


[[nodiscard]] lib::i64 recvmsg_write_iov(const Recvmsg_out& o, const ipc::Message& r) noexcept
{
    if (!(o.iov_cnt > 0 && o.iov_ptr != 0 && vm::user_ok(o.iov_ptr, 16, false))) {
        return static_cast<lib::i64>(0);
    }
    lib::u8 iov[16]{};
    arch::copy_from_user(iov, o.iov_ptr, sizeof(iov));
    const lib::u64 base = rd_le64(iov + 0);
    const lib::u64 room = rd_le64(iov + 8);
    //  载荷上限是 16 字节（w0/w1 各一个 u64），超出就往回夹，别读穿 tmp。
    const lib::u64 keep = (r.len < 16) ? r.len : 16;
    const lib::u64 n = (keep < room) ? keep : room;
    lib::u8 tmp[16]{};
    wr_le64(tmp + 0, r.w0);
    wr_le64(tmp + 8, r.w1);
    // 只校验真正要写的那 n 个字节：校验 16 字节会让"短缓冲 + 后面不可写"误报 -14。
    if (n > 0) {
        if (!vm::user_ok(base, n, true)) { return static_cast<lib::i64>(-14); }
        arch::copy_to_user(base, tmp, n);
    }
    return static_cast<lib::i64>(n);
}


[[nodiscard]] lib::i64 recvmsg_install_cap(proc::Pid me, const ipc::Message& r,
                                                  lib::u64 ctl_ptr) noexcept
{
    if (!r.has_cap || ctl_ptr == 0 || !vm::user_ok(ctl_ptr, 20, true)) {
        return static_cast<lib::i64>(0);
    }
    lib::u64 fd = 0;
    for (lib::u64 k = 3; k < proc::Max_fds; ++k) {
        const auto x = proc::fd_get(me, k);
        if (x.has_value() && !x.value().used) { fd = k; break; }
    }
    if (fd == 0) { return static_cast<lib::i64>(-24); }         // -EMFILE

    proc::File_desc nd{};
    nd.used = true;
    nd.kind = (r.cap_kind == cap::Kind::File) ? proc::Fd_kind_file
            : ((r.cap_kind == cap::Kind::Dir) ? proc::Fd_kind_dir : proc::Fd_kind_channel);
    nd.object = r.cap_object;
    nd.cap = r.cap;
    nd.ofd = r.attachment.token;
    proc::fd_set(me, fd, nd);

    lib::u8 ctl[20]{};
    wr_le64(ctl + 0, 20);
    wr_le32(ctl + 8, 1);                    // SOL_SOCKET
    wr_le32(ctl + 12, 1);                   // SCM_RIGHTS
    wr_le32(ctl + 16, static_cast<lib::u32>(fd));
    arch::copy_to_user(ctl_ptr, ctl, sizeof(ctl));
    return static_cast<lib::i64>(0);
}


[[nodiscard]] lib::i64 do_recvmsg(lib::u64 a0, lib::u64 a1) noexcept
{
    /* recvmsg(sockfd, msghdr*, flags) */
    const auto me = proc::current();
    const auto d = proc::fd_get(me, a0);
    if (!d.has_value() || !d.value().used || d.value().kind != 2) {
        return static_cast<lib::i64>(-9);                           // -EBADF
    }
    // 收窄必须在这里生效：sendmsg 一直有这条检查而 recvmsg 没有 —— 复核查出的不对称。
    // 缺 Recv 说明这个通道 fd 的授权上限里就没有收，那是 -EBADF（这个 fd 不能用于收）。
    // 注意位置：必须在【上面那个 if 块之外】。放进块里的话，只有 fd 非法时才跑得到，
    // 对合法 fd 永远不生效 —— 我第一版就是这么写错的（判据只断言 "< 0" 也没发现）。
    if (!proc::space_of(me).usable_raw(d.value().cap, cap::Kind::Channel,
                                       static_cast<lib::u16>(ipc::Channel::R::Recv),
                                       0)) {
        return static_cast<lib::i64>(-9);                                  // -EBADF
    }
    //  出队之前先把用户输出验掉，并确认有地方装能力：recv_at 一出队就收不回来。
    const auto h = recvmsg_read_hdr(a1);
    if (!h.has_value()) { return static_cast<lib::i64>(-14); }
    const lib::i64 pc = recvmsg_precheck(h.value());
    if (pc != 0) { return pc; }
    if (h.value().ctl_ptr != 0 && !fd_slot_available(me)) {
        return static_cast<lib::i64>(-24);                          // -EMFILE
    }

    auto r = ipc::recv_at(proc::space_of(me), d.value().cap);
    if (!r.has_value()) { return static_cast<lib::i64>(-11); }      // -EAGAIN

    // 负值是错误；非负值是实际写进接收向量的字节数（可能小于消息长度）。
    const lib::i64 w = recvmsg_write_iov(h.value(), r.value());
    const lib::i64 installed = w < 0 ? w : recvmsg_install_cap(me, r.value(), h.value().ctl_ptr);
    // fd_set 已取得自己的 OFD 引用；无控制缓冲或安装失败时还要释放临时能力。
    if (r.value().has_cap && (installed < 0 || h.value().ctl_ptr == 0)) {
        (void)proc::space_of(me).release(r.value().cap);
    }
    ipc::discard_attachment(r.value());
    return installed < 0 ? installed : w;
}


} // namespace kernel::syscall
