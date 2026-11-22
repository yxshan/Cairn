/**
 * @brief fd 子系统的 syscall 实现（read/write 按 kind 分派、readv/writev、dup/dup3、fcntl、lseek、fstat、fd 表管理）。
 * @resp   实现 read / write / readv / writev / close / dup / dup3 / fcntl / lseek / fstat 的语义与错误码，以及 fd 表的分配与释放。
 * @nonresp 不做分派 —— 分表调度仍留在 `syscall.cpp` 的 `on_user_ecall` 里。
 * @onfail 语义不符时由 b3 的系统调用判据与 `make test` 报红，不降级为警告。
 * @note   单独成文件是为了消掉 `syscall.cpp` 的 Divergent Change（一个文件因多种无关原因被改）。
 */
#include "syscall_internal.hpp"

namespace kernel::syscall {

/* 这三个规模常量原本在 syscall.cpp 的匿名命名空间里，使用者（fd 组）搬过来之后跟着走。
 * 放在文件开头是因为下面的函数会用到它们；mover 只管函数、不管常量。 */
constexpr u64 kChunk = 512;
inline constexpr lib::u64 kChannel_read_wait_secs = 30;
inline constexpr lib::u64 kChannel_read_wait_ticks = kChannel_read_wait_secs * 10'000'000ull;

[[nodiscard]] lib::i64 fd_read(proc::Pid me, lib::u64 fd, lib::u64 uva, lib::u64 len) noexcept
{
    if (len == 0) { return 0; }
    if (!vm::user_ok(uva, len, true)) { return -14; }                  // -EFAULT

    const auto d = proc::fd_get(me, fd);
    if (!d.has_value() || !d.value().used) { return -9; }              // -EBADF（含 0/1/2 无表项）

    if (d.value().kind == 3) { return -21; }                           // -EISDIR
    // fd 0 是"控制台输入"，而 v1 没有输入源，所以回 `0`（EOF）。
    // 不能回 `-EBADF`：那会让 `read(0)` 变成"fd 没打开"这种非 Linux 语义，
    // 也是 busybox 的 `rm -r` 在没有 tty 时静默取默认答案的原因之一。
    if (d.value().kind == proc::Fd_kind_console) {
        return 0;
    }
    if (d.value().kind == 2) { return read_channel(me, fd, d, uva, len); }
    return read_file(me, fd, d, uva, len);
}


[[nodiscard]] lib::i64 fd_write(proc::Pid me, lib::u64 fd, lib::u64 uva, lib::u64 len) noexcept
{
    if (len == 0) { return 0; }
    if (!vm::user_ok(uva, len, false)) { return -14; }                 // -EFAULT

    const auto d = proc::fd_get(me, fd);
    const bool table_used = d.has_value() && d.value().used;

    // 先看 fd 表：0/1/2 可以是真表项（`dup3` 把文件/管道接上去），
    // 只有"表里没有"时才回落到"1/2 = 控制台"这个 v1 默认。
    // （"fd 0/1/2 成为真表项"正是这一步；重定向 `> file` 依赖它。）
    if (table_used && d.value().kind == 2) { return write_channel(me, fd, d, uva, len); }
    if (table_used && d.value().kind == proc::Fd_kind_file) { return write_file(me, fd, d, uva, len); }
    if (table_used && d.value().kind == proc::Fd_kind_console) { return write_console(uva, len); }
    // 不再"表里没有也往控制台写"。0/1/2 现在有真表项，所以 `close(1)` 之后
    // `write(1, …)` 必须回 `-EBADF`（Linux 语义），而不是悄悄写到串口 ——
    // 那会让"关掉了还能写"变成一个假成功。
    return -9;                                                         // -EBADF
}


[[nodiscard]] lib::i64 read_channel(proc::Pid me, lib::u64 fd,
                                    const lib::Optional<proc::File_desc>& d,
                                    lib::u64 uva, lib::u64 len) noexcept
{
    lib::u8 buf[kChunk]{};
        if (!proc::space_of(me).usable_raw(d.value().cap, cap::Kind::Channel,
                                           static_cast<lib::u16>(ipc::Channel::R::Recv),
                                           0)) {
            return -9;
        }
        const lib::u64 n = (len < kChunk) ? len : kChunk;
        // 空且仍有活着的写端时等到有数据；写端全没了才是 EOF（POSIX）。
        //
        // 曾经这里是"最多让出 20'000 次，到上界就按 EOF 返回 0"，慢生产者的输出因此被
        // 静默丢掉（实测 `X=$(busybox sleep 1; echo abc)` 打出 `S4=[]`；系统调用层里写者
        // 延后 40'000 次让出就收不到数据）。0 是 EOF 的意思，用它表示"还没等到"
        // 就是把谎话说成流结束。
        //
        // 所以上界换成墙钟（30 秒），超时打一条日志并回 `-EAGAIN`（明确错误，不再回 0）。
        // 判据顺序不变：先探一次读，再判"写端已关"就立刻回 0（僵尸写端不算活写端，
        // 见 `channel_has_writer`），既不挂住也不误判。
        const lib::u64 deadline = arch::read_time() + kChannel_read_wait_ticks;
        for (;;) {
            const auto r = ipc::pipe_read(static_cast<lib::usize>(d.value().object), buf,
                                          static_cast<lib::usize>(n));
            if (!r.has_value()) { return -5; }
            if (r.value() > 0) {
                arch::copy_to_user(uva, buf, r.value());
                return static_cast<lib::i64>(r.value());
            }
            // 顺序要紧：先判写端是否已关，再判超时。反过来的话，写端刚关的那一瞬间
            // 会被当成超时而回 EAGAIN，读循环就永远收不到 EOF。
            if (!channel_has_writer(me, fd, d.value().object)) { return 0; }   // 真 EOF
            if (arch::read_time() >= deadline) {
                lib::kprintf("[m0] read: 通道读等待超时（写端仍活着、%u 秒无数据）⇒ -EAGAIN，"
                             "不当作 EOF（fd=%u ch=%u）\n",
                             static_cast<unsigned long>(kChannel_read_wait_secs),
                             static_cast<unsigned long>(fd),
                             static_cast<unsigned long>(d.value().object));
                return -11;                                                    // -EAGAIN
            }
            sched::yield();
        }
}


[[nodiscard]] lib::i64 read_file(proc::Pid me, lib::u64 fd,
                                 const lib::Optional<proc::File_desc>& d,
                                 lib::u64 uva, lib::u64 len) noexcept
{
    lib::u8 buf[kChunk]{};
    if (!proc::space_of(me).usable_raw(d.value().cap, cap::Kind::File,
                                       static_cast<lib::u16>(fs::File_obj::R::Read),
                                       0)) {
        return -9;
    }
    // 偏移的真正宿主是打开文件描述（ofd）。`dup` 出来的 fd 与原来那个共享同一个
    // `ofd`，所以在任一边 `read`/`lseek` 都会移动另一个 fd 看到的偏移（POSIX）。
    // `ofd == 0` 时退回 fd 的私有偏移：那是 SCM_RIGHTS 传进来的 fd，
    // 或"ofd 表满"时的降级路径，两者都不共享偏移。
    const auto ofd = proc::ofd_get(me, d.value().ofd);
    const lib::u64 start = ofd.has_value() ? ofd.value().offset : d.value().offset;

    // 读循环与写循环同构：中途失败但已经读到东西就是短读，按 POSIX 返回累计值；
    // 一次都没读到才把 `-EIO` 透出去。`r == 0` 是 EOF，读循环在这里正常结束。
    lib::u64 done = 0;
    while (done < len) {
        const lib::u64 n = ((len - done) < kChunk) ? (len - done) : kChunk;
        const auto r = fs::read_at(d.value().object, start + done, buf,
                                   static_cast<lib::usize>(n));
        if (!r.has_value()) { return (done > 0) ? static_cast<lib::i64>(done) : -5; }
        if (r.value() == 0) { break; }                                 // EOF
        arch::copy_to_user(uva + done, buf, r.value());
        done += r.value();
        if (r.value() < n) { break; }
    }
    advance_offset(me, fd, d.value(), ofd, done);
    return static_cast<lib::i64>(done);
}


[[nodiscard]] lib::i64 write_channel(proc::Pid me, lib::u64 fd,
                                     const lib::Optional<proc::File_desc>& d,
                                     lib::u64 uva, lib::u64 len) noexcept
{
    // 先过通道的权利，再看读者：缺 `Send` 是 `-EBADF`（这个 fd 根本不能写），
    // 而"能写但没有读者"才是 `-EPIPE`。两个 errno 不能合并。
    if (!proc::space_of(me).usable_raw(d.value().cap, cap::Kind::Channel,
                                       static_cast<lib::u16>(ipc::Channel::R::Send),
                                       0)) {
        return -9;                                                 // -EBADF
    }
    //  POSIX：向没有读者的管道写是错误 —— 投 SIGPIPE（默认动作终止本进程）
    // 并回 `-EPIPE`。缺了这一条，"写进一个没人读的管道"会静默成功，
    // 而 `a | true` 这类命令会看起来正常（数据掉进黑洞）。
    // 信号在此刻只是挂上待决位，真正的投递在系统调用的收尾（`deliver_signal`）。
    if (!channel_has_reader(me, fd, d.value().object)) {
        lib::kprintf("[m0] write: pid=%u 向无读者的通道 %u 写 %u 字节"
                     " ⇒ 投 SIGPIPE(13) 并回 -EPIPE(-32)\n",
                     static_cast<unsigned long>(me),
                     static_cast<unsigned long>(d.value().object),
                     static_cast<unsigned long>(len));
        (void)proc::raise_signal(me, 13);
        return -32;                                                // -EPIPE
    }
    lib::u8 chunk[kChunk]{};
    lib::u64 done = 0;
    while (done < len) {
        const lib::u64 n = ((len - done) < kChunk) ? (len - done) : kChunk;
        arch::copy_from_user(chunk, uva + done, static_cast<lib::usize>(n));
        const auto w = ipc::pipe_write(static_cast<lib::usize>(d.value().object), chunk,
                                       static_cast<lib::usize>(n));
        if (!w.has_value()) { return (done > 0) ? static_cast<lib::i64>(done) : -5; }
        done += w.value();
        if (w.value() < n) { break; }                              // 短写
    }
    /* 一个字节都没写进去且不是错误（环满）时不能返回 0：POSIX 的 write 要么写至少
     * 一个字节、要么回错误，返回 0 会被用户态读成"成功但没写"，于是在自己的循环里空转。
     * 本内核的通道不阻塞，所以满员这一格按非阻塞语义回 EAGAIN。 */
    if (done == 0 && len > 0) { return -11; }                       // -EAGAIN（环满）
    return static_cast<lib::i64>(done);
}


[[nodiscard]] lib::i64 write_file(proc::Pid me, lib::u64 fd,
                                  const lib::Optional<proc::File_desc>& d,
                                  lib::u64 uva, lib::u64 len) noexcept
{
    //  先过权利，再看存储。缺 `File::Write` 说明这个 fd 在这条方向上没有写权利
    // （例如它以 `O_RDONLY` 打开，或写权利后来被 `cap_rights_limit` 收窄掉）。
    // 这两种在能力模型里是同一件事，所以只能共用一个 errno；按 POSIX 用 `-EBADF`
    // （与 `read_file` 对齐）。存储只读是另一道边界，那道回 `-EROFS`（参见 ADR-0026）。
    if (!proc::space_of(me).usable_raw(d.value().cap, cap::Kind::File,
                                       static_cast<lib::u16>(fs::File_obj::R::Write),
                                       0)) {
        return -9;                                                 // -EBADF
    }
    // 归档条目在内核镜像里，改它就是改代码段 —— 所以是 `-EROFS`，
    // 不是 ENOSYS，更不是假成功。
    // 用户态目前到不了这里：openat_existing 在入口就对"归档 + 写意图"回了 -EROFS，
    // 拿不到"有 Write 权利又指向归档条目"的 fd。保留作纵深防御，见已知限制清单。
    if (!fs::overlay_is(d.value().object)) { return -30; }         // -EROFS

    const auto ofd = proc::ofd_get(me, d.value().ofd);
    const lib::u64 start = ofd.has_value() ? ofd.value().offset : d.value().offset;

    lib::u8 chunk[kChunk]{};
    lib::u64 done = 0;
    while (done < len) {
        const lib::u64 n = ((len - done) < kChunk) ? (len - done) : kChunk;
        arch::copy_from_user(chunk, uva + done, static_cast<lib::usize>(n));
        const auto w = fs::overlay_write(d.value().object, start + done, chunk,
                                         static_cast<lib::usize>(n));
        // 一次都没写进去时把 errno 透出去（容量上限是 `-EFBIG`）；
        // 已经写了若干字节就是短写，按 POSIX 返回累计值。
        if (!w.has_value() && done == 0) {
            return (w.error() == fs::Fs_err::Too_big) ? -27 : -5;  // -EFBIG / -EIO
        }
        if (!w.has_value()) { break; }                              // 短写
        done += w.value();
        if (w.value() < n) { break; }                              // 短写
    }
    // 偏移只在真的写了东西时才推进，而且推进量与返回值一致 ——
    // 短写时如果按请求长度推进，下一次写就会跳过一段没写过的位置。
    advance_offset(me, fd, d.value(), ofd, done);
    return static_cast<lib::i64>(done);
}


[[nodiscard]] lib::i64 write_console(lib::u64 uva, lib::u64 len) noexcept
{
    lib::u8 chunk[kChunk]{};
    lib::u64 done = 0;
    while (done < len) {
        const lib::u64 n = ((len - done) < kChunk) ? (len - done) : kChunk;
        arch::copy_from_user(chunk, uva + done, static_cast<lib::usize>(n));
        for (lib::u64 k = 0; k < n; ++k) { lib::putc(static_cast<char>(chunk[k])); }
        done += n;
    }
    return static_cast<lib::i64>(done);
}


void advance_offset(proc::Pid me, lib::u64 fd, const proc::File_desc& d,
                    const lib::Optional<proc::Ofd>& ofd, lib::u64 done) noexcept
{
    if (done == 0) { return; }
    if (ofd.has_value()) {
        auto o = ofd.value();
        o.offset += done;
        proc::ofd_set(me, d.ofd, o);
        return;
    }
    auto nd = d;
    nd.offset += done;
    proc::fd_set(me, fd, nd);
}


[[nodiscard]] lib::u16 ppoll_revents(proc::Pid me, lib::i32 raw_fd, lib::u16 want) noexcept
{
    constexpr lib::u16 kPollin = 0x1, kPollout = 0x4, kPollhup = 0x10;
    if (raw_fd < 0) { return 0; }
    const auto d = proc::fd_get(me, static_cast<lib::u64>(raw_fd));
    if (!d.has_value() || !d.value().used || d.value().kind != proc::Fd_kind_channel) {
        //  want 为 0 时这个掩码自然也是 0，与原来的 `else if (want != 0)` 等价。
        return static_cast<lib::u16>(want & (kPollin | kPollout));
    }
    lib::u16 rev = 0;
    if ((want & kPollin) != 0) {
        rev |= kPollin;
        if (!channel_has_writer(me, static_cast<lib::u64>(raw_fd), d.value().object)) {
            rev |= kPollhup;
        }
    }
    if ((want & kPollout) != 0) { rev |= kPollout; }
    return rev;
}


[[nodiscard]] lib::i64 do_read(lib::u64 a0, lib::u64 a1, lib::u64 a2) noexcept
{
    return static_cast<lib::i64>(fd_read(proc::current(), a0, a1, a2));
}


[[nodiscard]] lib::i64 do_write(lib::u64 a0, lib::u64 a1, lib::u64 a2) noexcept
{
    return static_cast<lib::i64>(fd_write(proc::current(), a0, a1, a2));
}


[[nodiscard]] lib::i64 do_close(lib::u64 a0) noexcept
{
    const auto me = proc::current();
    const auto d = proc::fd_get(me, a0);
    if (!d.has_value() || !d.value().used) {
        return static_cast<lib::i64>(-9);                            // -EBADF
    }
    close_fd(me, a0);            // 能力 + 通道引用计数 + ofd（三件事在同一处）
    return 0;
}


[[nodiscard]] lib::i64 do_dup(lib::u64 a0) noexcept
{
    const auto me = proc::current();
    const auto d = proc::fd_get(me, a0);
    if (!d.has_value() || !d.value().used) { return static_cast<lib::i64>(-9); }
    const lib::u64 nfd = alloc_fd(me, 3);
    if (nfd == 0) { return static_cast<lib::i64>(-24); }        // -EMFILE
    auto nd = d.value();
    if (fd_has_cap(d.value())) {              // G2：控制台没有能力可复制
        const auto copy = proc::space_of(me).duplicate_slot(d.value().cap);
        if (!copy.has_value()) { return static_cast<lib::i64>(-24); }
        nd.cap = copy.value();
    }
    nd.cloexec = false;                       // `dup` 恒清 CLOEXEC（POSIX）
    proc::fd_set(me, nfd, nd);
    return static_cast<lib::i64>(nfd);
}


[[nodiscard]] lib::i64 do_dup3(lib::u64 a0, lib::u64 a1, lib::u64 a2) noexcept
{
    const auto me = proc::current();
    if ((a2 & ~0x8'0000ull) != 0) { return static_cast<lib::i64>(-22); }   // -EINVAL
    if (a0 == a1) { return static_cast<lib::i64>(-22); }                    // -EINVAL
    if (a1 >= proc::Max_fds) { return static_cast<lib::i64>(-9); }          // -EBADF
    const auto d = proc::fd_get(me, a0);
    if (!d.has_value() || !d.value().used) { return static_cast<lib::i64>(-9); }

    //  先把新描述符准备好，成功之后才动目标：Linux 的 dup2/dup3 在失败时
    // 不改变 newfd（do_dup2 直到最后一步才 fd_install）。先把目标关掉会让一次
    // 失败的 dup3(x, 1) 静默丢掉 fd 1。
    // @see docs/v1/子代理-t15-修复说明.md
    auto nd = d.value();
    if (fd_has_cap(d.value())) {              // 控制台没有能力可复制
        const auto copy = proc::space_of(me).duplicate_slot(d.value().cap);
        if (!copy.has_value()) { return static_cast<lib::i64>(-24); }       // -EMFILE
        nd.cap = copy.value();
    }
    nd.cloexec = (a2 & 0x8'0000ull) != 0;

    //  目标已被占用时，用与 close 完全同一条收尾路径释放被覆盖者：
    // 能力、通道引用计数、以及打开文件描述（ofd）。
    close_fd(me, a1);
    proc::fd_set(me, a1, nd);
    return static_cast<lib::i64>(a1);
}


[[nodiscard]] lib::i64 do_readv(lib::u64 a0, lib::u64 a1, lib::u64 a2) noexcept
{
    const auto me = proc::current();
    if (a2 > 8) { return static_cast<lib::i64>(-22); }
    lib::i64 total = 0;
    for (lib::u64 i = 0; i < a2; ++i) {
        if (!vm::user_ok(a1 + i * 16, 16, false)) { total = -14; break; }
        lib::u8 iov[16]{};
        arch::copy_from_user(iov, a1 + i * 16, sizeof(iov));
        const lib::u64 base = rd_le64(iov + 0);
        const lib::u64 len  = rd_le64(iov + 8);
        const lib::i64 r = fd_read(me, a0, base, len);
        if (r < 0) { total = (total > 0) ? total : r; break; }
        total += r;
        if (r < static_cast<lib::i64>(len)) { break; }                   // 短读/EOF
    }
    return total;
}


[[nodiscard]] lib::i64 do_writev(lib::u64 a0, lib::u64 a1, lib::u64 a2) noexcept
{
    /* writev(fd, iov, iovcnt) —— 逐项写，返回累计字节数（POSIX 允许短写） */
    const auto me = proc::current();
    if (a2 > 8) { return static_cast<lib::i64>(-22); }              // -EINVAL
    lib::i64 total = 0;
    for (lib::u64 i = 0; i < a2; ++i) {
        if (!vm::user_ok(a1 + i * 16, 16, false)) { total = -14; break; }
        lib::u8 iov[16]{};
        arch::copy_from_user(iov, a1 + i * 16, sizeof(iov));
        const lib::u64 base = rd_le64(iov + 0);
        const lib::u64 len  = rd_le64(iov + 8);
        const lib::i64 r = fd_write(me, a0, base, len);
        if (r < 0) { total = (total > 0) ? total : r; break; }
        total += r;
        if (r < static_cast<lib::i64>(len)) { break; }                   // 短写
    }
    return total;
}


[[nodiscard]] lib::i64 fcntl_dup_fd(proc::Pid me, proc::File_desc d, bool want_cloexec,
                                           lib::u64 from) noexcept
{
    const lib::u64 nfd = alloc_fd(me, from);
    if (nfd == 0) { return static_cast<lib::i64>(-24); }        // -EMFILE
    auto nd = d;
    if (fd_has_cap(d)) {                                        // 控制台没有能力可复制
        const auto copy = proc::space_of(me).duplicate_slot(d.cap);
        if (!copy.has_value()) { return static_cast<lib::i64>(-24); }
        nd.cap = copy.value();
    }
    nd.cloexec = want_cloexec;
    proc::fd_set(me, nfd, nd);
    return static_cast<lib::i64>(nfd);
}


[[nodiscard]] lib::i64 fcntl_unsupported(lib::u64 fd, lib::u64 cmd) noexcept
{
    lib::kprintf("[m0] fcntl: fd=%u cmd=0x%x -> EINVAL\n",
                 static_cast<unsigned>(fd), static_cast<unsigned>(cmd));
    return static_cast<lib::i64>(-22);      // -EINVAL
}


[[nodiscard]] lib::i64 do_fcntl(lib::u64 a0, lib::u64 a1, lib::u64 a2) noexcept
{
    //  fcntl(fd, cmd, arg) —— v1 只做与 fd 生命周期有关的那几条（busybox 实测调用 23 次）：
    // F_DUPFD(0) / F_GETFD(1) / F_SETFD(2) / F_GETFL(3) / F_SETFL(4)；
    // 其余（F_GETLK/F_SETLK/F_SETLKW/F_GETOWN…）则 `-EINVAL`，不假装支持锁。
    const auto me = proc::current();
    const auto d = proc::fd_get(me, a0);
    if (!d.has_value() || !d.value().used) { return static_cast<lib::i64>(-9); }
    switch (a1) {
    case 0:                                     // F_DUPFD：最小可用 fd ≥ arg
    case 1030:                                  // F_DUPFD_CLOEXEC：同上，且新 fd 置 CLOEXEC
        //  busybox 的 shell 保存 fd 时用 1030（反汇编里 5 处），缺了它嵌套层的
        // 重定向会直接失败。两者只差一个 CLOEXEC 位。
        // @see docs/v1/子代理-t15-修复说明.md
        return fcntl_dup_fd(me, d.value(), a1 == 1030, (a2 >= 3) ? a2 : 3);
    case 1:                                     // F_GETFD
        return static_cast<lib::i64>(d.value().cloexec ? 1u : 0u);  // FD_CLOEXEC
    case 2: {                                   // F_SETFD
        auto nd = d.value();
        nd.cloexec = (a2 & 1u) != 0;
        proc::fd_set(me, a0, nd);
        return 0;
    }
    case 3:                                     // F_GETFL：v1 只有"读/写"两种能力
        return static_cast<lib::i64>((d.value().kind == 2) ? 0x800u   /* O_NONBLOCK（管道是非阻塞的） */
                                     : ((d.value().kind == 1) ? 0u : 0u));
    case 4:                                     // F_SETFL：接受并忽略（非阻塞恒真）
        return 0;
    default:
        return fcntl_unsupported(a0, a1);
    }
}


[[nodiscard]] lib::i64 lseek_base_of(lib::u64 whence, lib::u64 cur, lib::u64 size) noexcept
{
    switch (whence) {
    case 0: return 0;                                                     // SEEK_SET
    case 1: return static_cast<lib::i64>(cur);                            // SEEK_CUR
    case 2: return static_cast<lib::i64>(size);                           // SEEK_END
    default: return -1;
    }
}


[[nodiscard]] lib::i64 do_lseek(lib::u64 a0, lib::u64 a1, lib::u64 a2) noexcept
{
    const auto me = proc::current();
    const auto d = proc::fd_get(me, a0);
    if (!d.has_value() || !d.value().used) { return static_cast<lib::i64>(-9); }
    if (d.value().kind == 2 || d.value().kind == 3 || d.value().kind == 4) {
        return static_cast<lib::i64>(-29);                                  // -ESPIPE
    }
    // 收窄必须在这里生效：Seek 是文件的专属权利（参见 ADR-0024）。
    // 能走到这里的 kind 必然是文件 —— 上面已把通道、目录、控制台挡成 ESPIPE。
    if (!proc::space_of(me).usable_raw(d.value().cap, cap::Kind::File,
                                       static_cast<lib::u16>(fs::File_obj::R::Seek),
                                       0)) {
        return static_cast<lib::i64>(-13);                                  // -EACCES
    }
    const auto sz = fs::size_of(d.value().object);
    const lib::u64 size = sz.has_value() ? sz.value() : 0;
    const auto off = static_cast<lib::i64>(a1);                                  // 有符号
    // `SEEK_CUR` 的基准与结果的落点都必须是共享的打开文件描述：
    // 用 fd 的私有偏移会让 `dup` 出来的另一个 fd 看不到这次移动。
    const auto ofd = proc::ofd_get(me, d.value().ofd);
    const lib::u64 cur = ofd.has_value() ? ofd.value().offset : d.value().offset;
    const lib::i64 base = lseek_base_of(a2, cur, size);
    if (base < 0) { return static_cast<lib::i64>(-22); }                     // -EINVAL
    const lib::i64 nv = base + off;
    if (nv < 0) { return static_cast<lib::i64>(-22); }
    if (ofd.has_value()) {
        auto o = ofd.value();
        o.offset = static_cast<lib::u64>(nv);
        proc::ofd_set(me, d.value().ofd, o);
    } else {
        auto nd = d.value();
        nd.offset = static_cast<lib::u64>(nv);
        proc::fd_set(me, a0, nd);
    }
    return nv;
}


[[nodiscard]] lib::i64 do_fstat(lib::u64 a0, lib::u64 a1) noexcept
{
    const auto me = proc::current();
    if (a1 == 0 || !vm::user_ok(a1, 128, true)) { return static_cast<lib::i64>(-14); }
    const lib::u64 now = arch::read_time() / 10'000'000ull;      // 10 MHz 则 秒
    lib::u8 st[128]{};
    const auto d = proc::fd_get(me, a0);
    if (!d.has_value() || !d.value().used) {
        //  G2：0/1/2 现在有真表项（`Fd_kind_console`，走下面的 kind 分支）则
        // 这里不再给 0/1/2 兜底；没表项就是 `-EBADF`（Linux 语义）。
        return static_cast<lib::i64>(-9);                          // -EBADF
    }
    if (d.value().kind == 1) {                               // 文件
        // GetAttr 同理：收窄到 0 之后 fstat 不该再成功（参见 ADR-0024）。
        // 只对文件生效：目录与控制台没有 GetAttr 权利，加在这里会误伤 ls。
        if (!proc::space_of(me).usable_raw(d.value().cap, cap::Kind::File,
                                           static_cast<lib::u16>(fs::File_obj::R::GetAttr),
                                           0)) {
            return static_cast<lib::i64>(-13);                              // -EACCES
        }
        const auto sz = fs::size_of(d.value().object);
        fill_stat(st, d.value().object, 0o100644u, 1,
                  sz.has_value() ? sz.value() : 0, fs::mtime_of(d.value().object));
    } else if (d.value().kind == 3) {                        // 目录
        fill_stat(st, d.value().object, 0o040755u, 1, 0, now);
    } else if (d.value().kind == 4) {                        // 控制台（字符设备）
        fill_stat(st, a0, 0o020600u, 1, 0, now);
    } else {                                                 // 管道
        fill_stat(st, d.value().object, 0o010600u, 1, 0, now);
    }
    arch::copy_to_user(a1, st, 128);
    return 0;
}


/* 还有别的 fd 指着这个通道吗（跨进程看）。
 *
 * 引用计数必须跨进程：管道的两端常常分处两个进程（shell 的管道就是这样），
 * 只看本进程的 fd 表会在 shell 关掉自己那一份时把整条通道回收掉，
 * 另一端的 read/write 随即拿到 EIO —— 表现为"管道偶尔断在中间"。
 *
 * 参数 `me`/`fd` 是"正在关的那一个"，扫的时候要跳过它自己。 */
[[nodiscard]] static bool channel_in_use(proc::Pid me, lib::u64 fd, lib::u64 ch) noexcept
{
    // 用"进程号 × fd 号"摊平成一个下标来扫，而不是双层循环：
    // 双层循环里那个"跳过自己"的 `continue` 会多压一层嵌套（新函数必须直接合规，参见 F11）。
    const lib::u64 slots = static_cast<lib::u64>(proc::Max_procs) * proc::Max_fds;
    for (lib::u64 i = 0; i < slots; ++i) {
        const auto pid = static_cast<proc::Pid>(i / proc::Max_fds + 1);
        const lib::u64 k = i % proc::Max_fds;
        if (pid == me && k == fd) { continue; }
        const auto x = proc::fd_get(pid, k);
        if (x.has_value() && x.value().used && x.value().kind == proc::Fd_kind_channel &&
            x.value().object == ch) { return true; }
    }
    return false;
}

/* 本进程里还有别的 fd 共享同一个打开文件描述吗。 */
[[nodiscard]] static bool ofd_in_use(proc::Pid me, lib::u64 fd, lib::u64 ofd) noexcept
{
    for (lib::u64 k = 0; k < proc::Max_fds; ++k) {
        if (k == fd) { continue; }
        const auto x = proc::fd_get(me, k);
        if (x.has_value() && x.value().used && x.value().ofd == ofd) { return true; }
    }
    return false;
}

void close_fd(proc::Pid me, lib::u64 fd) noexcept
{
    const auto d = proc::fd_get(me, fd);
    if (!d.has_value() || !d.value().used) { return; }
    if (fd_has_cap(d.value())) { (void)proc::space_of(me).release(d.value().cap); }

    /* 若是管道/套接字端，且没有别的 fd 还指着同一个通道，就回收通道。 */
    if (d.value().kind == proc::Fd_kind_channel) {
        const lib::u64 ch = d.value().object;
        if (!channel_in_use(me, fd, ch)) { ipc::release(static_cast<lib::usize>(ch)); }
    }
    // 打开文件描述：只在最后一个引用者消失时才回收。
    // 早了会让 `dup` 出来的另一个 fd 失去共享偏移；晚了就是泄漏槽位。
    if (d.value().ofd != 0 && !ofd_in_use(me, fd, d.value().ofd)) {
        proc::ofd_set(me, d.value().ofd, proc::Ofd{});
    }
    proc::fd_set(me, fd, proc::File_desc{});          // used = false
}


void close_cloexec_fds(proc::Pid me) noexcept
{
    for (lib::u64 k = 0; k < proc::Max_fds; ++k) {
        const auto d = proc::fd_get(me, k);
        if (d.has_value() && d.value().used && d.value().cloexec) { close_fd(me, k); }
    }
}


void release_all_fds(proc::Pid me) noexcept
{
    for (lib::u64 k = 0; k < proc::Max_fds; ++k) {
        const auto d = proc::fd_get(me, k);
        if (d.has_value() && d.value().used) { close_fd(me, k); }
    }
}


[[nodiscard]] lib::u64 alloc_fd(proc::Pid me, lib::u64 from) noexcept
{
    for (lib::u64 k = from; k < proc::Max_fds; ++k) {
        const auto d = proc::fd_get(me, k);
        if (!d.has_value() || !d.value().used) { return k; }
    }
    return 0;
}



} // namespace kernel::syscall
