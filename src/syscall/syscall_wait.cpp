#include "syscall_internal.hpp"

/**
 * @brief 等待的 syscall 适配：用户超时、就绪扫描与错误码。
 * @resp 检查用户输入和待决信号，在事件序号保护下登记并重查条件。
 * @nonresp 不拥有调度记录，不实现信号投递或通道存储。
 * @onfail 指针错误 EFAULT，输入超限 EINVAL，临时掩码 EOPNOTSUPP。
 */
namespace kernel::syscall {

lib::i64 wait_deadline(lib::u64 address, lib::u64& deadline) noexcept
{
    deadline = sched::No_deadline;
    if (address == 0) { return 0; }
    if (!vm::user_ok(address, 16, false)) { return -14; }
    lib::u8 ts[16]{};
    arch::copy_from_user(ts, address, sizeof(ts));
    const auto sec = rd_le64(ts);
    const auto nsec = rd_le64(ts + 8);
    if (sec > 3600 || nsec >= 1'000'000'000ull) { return -22; }
    // 向上取整到 100 ns，避免把非零请求缩短为零。
    deadline = arch::read_time() + sec * 10'000'000ull + (nsec + 99) / 100;
    return 0;
}

lib::i64 wait_event(sched::Wait_key key, lib::u64 epoch, lib::u64 deadline) noexcept
{
    if (proc::has_interrupting_signal(proc::current())) { return -4; }
    const auto result = sched::wait(key, epoch, deadline);
    if (proc::has_interrupting_signal(proc::current())) { return -4; }
    if (result == sched::Wait_result::Interrupted) { return -4; }
    if (result == sched::Wait_result::Unavailable) { return -11; }
    return result == sched::Wait_result::Timeout ? 0 : 1;
}

namespace {
lib::i64 scan_poll(lib::u64 ufds, lib::u64 nfds) noexcept
{
    lib::i64 ready = 0;
    for (lib::u64 i = 0; i < nfds; ++i) {
        lib::u8 pb[8]{};
        arch::copy_from_user(pb, ufds + i * 8, sizeof(pb));
        const auto fd = static_cast<lib::i32>(rd_le32(pb));
        const auto rev = ppoll_revents(proc::current(), fd, rd_le16(pb + 4));
        wr_le16(pb + 6, rev);
        arch::copy_to_user(ufds + i * 8, pb, sizeof(pb));
        if (rev != 0) { ++ready; }
    }
    return ready;
}
} // namespace

lib::i64 do_ppoll(lib::u64 ufds, lib::u64 nfds, lib::u64 timeout,
                  lib::u64 sigmask, lib::u64 sigsize) noexcept
{
    if (nfds > 16) { return -22; }
    if (sigmask != 0) { return sigsize == 8 ? -95 : -22; }
    if (nfds != 0 && !vm::user_ok(ufds, nfds * 8, true)) { return -14; }
    lib::u64 deadline = sched::No_deadline;
    const auto error = wait_deadline(timeout, deadline);
    if (error != 0) { return error; }
    for (;;) {
        const auto epoch = sched::event_epoch();
        const auto ready = scan_poll(ufds, nfds);
        if (ready != 0) { return ready; }
        if (deadline != sched::No_deadline && arch::read_time() >= deadline) { return 0; }
        const auto result = wait_event({sched::Wait_kind::Io, 0}, epoch, deadline);
        if (result < 0) { return result; }
    }
}
} // namespace kernel::syscall
