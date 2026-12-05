/**
 * @brief misc 子系统的 syscall 实现（时间、uname、能力读改、终端 ioctl）。
 * @resp   实现 nanosleep / clock_gettime / uname / cap_rights_* / ioctl 的语义与错误码。
 * @nonresp 不做分派 —— 分表调度仍留在 `syscall.cpp` 的 `on_user_ecall` 里。
 * @onfail 语义不符时由 b3 的系统调用判据与 `make test` 报红，不降级为警告。
 * @note   单独成文件是为了消掉 `syscall.cpp` 的 Divergent Change（一个文件因多种无关原因被改）。
 */
#include "syscall_internal.hpp"

namespace kernel::syscall {

[[nodiscard]] lib::i64 do_nanosleep(lib::u64 a0, lib::u64 a1) noexcept
{
    if (a0 == 0) { return -14; }
    lib::u64 until = 0;
    const auto error = wait_deadline(a0, until);
    if (error != 0) { return error; }
    if (a1 != 0 && !vm::user_ok(a1, 16, true)) { return -14; }
    lib::i64 result = 0;
    while (arch::read_time() < until) {
        result = wait_event({sched::Wait_kind::Timer, 0}, sched::event_epoch(), until);
        if (result <= 0) { break; }
    }
    if (a1 != 0) {
        const auto now = arch::read_time();
        const auto remaining = until > now ? (until - now) * 100 : 0;
        lib::u8 ts[16]{};
        wr_le64(ts, remaining / 1'000'000'000ull);
        wr_le64(ts + 8, remaining % 1'000'000'000ull);
        arch::copy_to_user(a1, ts, sizeof(ts));
    }
    return result < 0 ? result : 0;
}


[[nodiscard]] lib::i64 do_clock_gettime(lib::u64 a0, lib::u64 a1) noexcept
{
    //  A7：没有 RTC，所以只有一个时间源 —— `time` CSR（10 MHz）。
    // REALTIME 从 0 起（= 1970 纪元），MONOTONIC/BOOTTIME/RAW 同源。
    const lib::u64 c = a0;
    if (c != 0 && c != 1 && c != 4 && c != 7) { return -22; }  // -EINVAL
    if (a1 == 0 || !vm::user_ok(a1, 16, true)) { return -14; }
    const lib::u64 ns = arch::read_time() * 100ull;              // 10 MHz 则 100 ns/tick
    lib::u8 ts[16]{};
    wr_le64(ts + 0, ns / 1'000'000'000ull);
    wr_le64(ts + 8, ns % 1'000'000'000ull);
    arch::copy_to_user(a1, ts, sizeof(ts));
    return static_cast<lib::i64>(0);
}


[[nodiscard]] lib::i64 do_uname(lib::u64 a0) noexcept
{
    //  A7/§9 D3 的"合成视图"：libc 与 applet 用它做显示与分支判断。
    // ⚠️ 明确标注：这是一份合成的 utsname（v1 不是 Linux），
    // `sysname` 取 "Linux" 是因为很多 applet 以它分支（与 `AT_UID=0` 同一类）。
    if (a0 == 0 || !vm::user_ok(a0, 390, true)) { return -14; }
    lib::u8 u[390]{};
    const char* fields[6] = { "Linux", "dsh", "1.0.0-v14", "#1 v1", "riscv64", "(none)" };
    for (unsigned i = 0; i < 6; ++i) {
        lib::u64 n = 0;
        while (fields[i][n] != 0 && n < 64) { u[i * 65 + n] = static_cast<lib::u8>(fields[i][n]); ++n; }
    }
    arch::copy_to_user(a0, u, sizeof(u));
    return static_cast<lib::i64>(0);
}


[[nodiscard]] lib::i64 do_cap_rights_limit(lib::u64 a0, lib::u64 a1) noexcept
{
    /* 单调收窄一个 fd 的能力权利（参见 ADR-0024）。掩码打包格式见 syscall.hpp。 */
    const auto me = proc::current();
    const auto d = proc::fd_get(me, a0);
    if (!d.has_value() || !d.value().used) { return -9; }   // -EBADF
    if (!fd_has_cap(d.value())) { return -1; }              // -EPERM
    const auto packed  = static_cast<lib::u32>(a1);
    const auto rights  = static_cast<lib::u16>(packed & 0xFFFFu);
    const auto generic = static_cast<lib::u8>((packed >> 16) & 0xFFu);
    // 单调性由 narrow 自己保证：放大时返回 false 且不改任何状态。
    if (!proc::space_of(me).narrow(d.value().cap, rights, generic)) {
        return -1;                                                 // -EPERM
    }
    return static_cast<lib::i64>(0);
}


[[nodiscard]] lib::i64 do_cap_rights_get(lib::u64 a0) noexcept
{
    const auto me = proc::current();
    const auto d = proc::fd_get(me, a0);
    if (!d.has_value() || !d.value().used) { return -9; }   // -EBADF
    if (!fd_has_cap(d.value())) { return -1; }              // -EPERM
    const auto m = proc::space_of(me).mask_of(d.value().cap);
    return static_cast<lib::i64>(m.has_value() ? static_cast<u64>(m.value()) : static_cast<u64>(-1));
}


namespace {
// RISC-V Linux asm-generic termios，字段顺序参见 ADR-0032。
constexpr lib::usize Termios_size = 36;
constexpr lib::u32 Icrnl = 0x100;
constexpr lib::u32 Isig = 0x01;
constexpr lib::u32 Icanon = 0x02;
constexpr lib::u32 Echo = 0x08;
constexpr lib::u32 Echoe = 0x10;
constexpr lib::u32 Local_flags = Isig | Icanon | Echo | Echoe;
constexpr lib::usize Vintr = 17;
constexpr lib::usize Verase = 19;
constexpr lib::usize Veof = 21;
constexpr lib::usize Vmin = 23;

lib::i64 ioctl_tcgets(lib::u64 address) noexcept
{
    if (!vm::user_ok(address, Termios_size, true)) { return -14; }
    const auto state = dev::console_settings();
    lib::u8 bytes[Termios_size]{};
    wr_le32(bytes, state.cr_to_nl ? Icrnl : 0);
    wr_le32(bytes + 12, (state.signals ? Isig : 0) | (state.canonical ? Icanon : 0)
        | (state.echo ? Echo : 0) | (state.echo_erase ? Echoe : 0));
    bytes[Vintr] = state.interrupt;
    bytes[Verase] = state.erase;
    bytes[Veof] = state.eof;
    bytes[Vmin] = 1;
    arch::copy_to_user(address, bytes, sizeof(bytes));
    return 0;
}

bool supported_cc(const lib::u8 (&bytes)[Termios_size]) noexcept
{
    for (lib::usize i = 16; i < Termios_size; ++i) {
        if (i == Vintr || i == Verase || i == Veof || i == Vmin) { continue; }
        if (bytes[i] != 0) { return false; }
    }
    return bytes[Vmin] == 1;
}

lib::i64 ioctl_tcsets(lib::u64 address) noexcept
{
    if (!vm::user_ok(address, Termios_size, false)) { return -14; }
    lib::u8 bytes[Termios_size]{};
    arch::copy_from_user(bytes, address, sizeof(bytes));
    const auto input = rd_le32(bytes);
    const auto local = rd_le32(bytes + 12);
    if ((input & ~Icrnl) != 0 || (local & ~Local_flags) != 0
        || rd_le32(bytes + 4) != 0 || rd_le32(bytes + 8) != 0 || !supported_cc(bytes)) {
        return -95;
    }
    const bool was_ready = dev::console_readable();
    dev::console_set_settings({.canonical = (local & Icanon) != 0,
        .echo = (local & Echo) != 0, .echo_erase = (local & Echoe) != 0,
        .cr_to_nl = (input & Icrnl) != 0, .erase = bytes[Verase], .eof = bytes[Veof],
        .signals = (local & Isig) != 0, .interrupt = bytes[Vintr]});
    if (!was_ready && dev::console_readable()) { sched::notify({sched::Wait_kind::Console, dev::Console_object}); }
    return 0;
}

lib::i64 ioctl_winsize(lib::u64 a2) noexcept
{
    if (!vm::user_ok(a2, 8, true)) { return -14; }
    lib::u8 ws[8]{};
    ws[0] = 24; ws[2] = 80;
    arch::copy_to_user(a2, ws, sizeof(ws));
    return 0;
}

lib::i64 ioctl_terminal(proc::Pid me, const proc::File_desc& fd,
                        lib::u32 req, lib::u64 address) noexcept
{
    if (fd.kind != proc::Fd_kind_console) { return -25; }
    const bool read = console_permits(me, fd, dev::Console::R::Read);
    if (!read && !console_permits(me, fd, dev::Console::R::Write)) { return -1; }
    if (req == 0x5401u) { return ioctl_tcgets(address); }
    if (req == 0x5413u) { return ioctl_winsize(address); }
    if (!read) { return -1; }
    if (req == 0x5404u) { return -95; } // TCSETSF 还需真实的输入清空语义。
    return ioctl_tcsets(address);
}

lib::i64 ioctl_foreground(proc::Pid me, const proc::File_desc& fd,
                         bool change, lib::u64 address) noexcept
{
    if (fd.kind != proc::Fd_kind_console || !proc::has_controlling_terminal(me)) { return -25; }
    if (change && !console_permits(me, fd, dev::Console::R::Foreground)) { return -1; }
    if (!change && !console_permits(me, fd, dev::Console::R::Read)
        && !console_permits(me, fd, dev::Console::R::Write)
        && !console_permits(me, fd, dev::Console::R::Foreground)) { return -1; }
    if (!vm::user_ok(address, 4, !change)) { return -14; }
    lib::u8 value[4]{};
    if (!change) {
        wr_le32(value, proc::terminal_group());
        arch::copy_to_user(address, value, sizeof(value));
        return 0;
    }
    arch::copy_from_user(value, address, sizeof(value));
    const auto group = static_cast<lib::i32>(rd_le32(value));
    if (group <= 0) { return -22; }
    if (!proc::set_terminal_group(me, static_cast<proc::Pid>(group))) { return -1; }
    sched::notify({sched::Wait_kind::Console, dev::Console_object});
    return 0;
}
} // namespace

[[nodiscard]] lib::i64 do_ioctl(lib::u64 a0, lib::u64 a1, lib::u64 a2) noexcept
{
    //  B3 §6：白名单。没列入的一律 `-ENOTTY` 并留日志 —— A3 是测量项，
    // 日志里的 `req=` 就是"busybox 到底要什么"的一手答案。
    const auto me = proc::current();
    /* G2：所有 fd（含 0/1/2）都必须有真表项 */
    const auto d = proc::fd_get(me, a0);
    if (!d.has_value() || !d.value().used) { return -9; }
    const lib::u32 req = static_cast<lib::u32>(a1);
    switch (req) {
    case 0x5401u: // TCGETS
    case 0x5402u: // TCSETS
    case 0x5403u: // TCSETSW，串口写同步提交，当前无软件输出队列。
    case 0x5404u: // TCSETSF
    case 0x5413u: // TIOCGWINSZ
        return ioctl_terminal(me, d.value(), req, a2);
    case 0x540Fu: return ioctl_foreground(me, d.value(), false, a2); // TIOCGPGRP
    case 0x5410u: return ioctl_foreground(me, d.value(), true, a2);  // TIOCSPGRP
    case 0x540Eu:                                   // TIOCSCTTY
    case 0x5422u:                                   // TIOCNOTTY
        return d.value().kind == proc::Fd_kind_console ? -95 : -25;
    case 0x541Bu: return ioctl_fionread(a2);        // FIONREAD：v1 不报告可读字节数
    default:
        lib::kprintf("[m0] ioctl: fd=%u req=0x%x -> ENOTTY\n",
                     static_cast<unsigned long>(a0), static_cast<unsigned long>(a1));
        return static_cast<lib::i64>(-25);
    }
    return 0;   // 不可达：上面每条路径都已 return
}


[[nodiscard]] lib::i64 ioctl_fionread(lib::u64 a2) noexcept
{
    if (!vm::user_ok(a2, 4, true)) { return static_cast<lib::i64>(-14); }
    lib::u8 z[4]{};
    arch::copy_to_user(a2, z, sizeof(z));
    return static_cast<lib::i64>(0);
}


} // namespace kernel::syscall
