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
    // `busybox sleep 1` 曾以 exit 0 结束却根本没睡（`nanosleep` 回了 ENOSYS）。
    // 这不是"范围外就可以不管"：`sleep` 被用作门禁或节拍时会静默假通过。
    // v1 的实现是"让出 + 看 `time` CSR"（10 MHz）：它真的等到墙上时间过去，
    // 而且 `sched::yield()` 让时钟中断与别的进程照常跑（不是忙等独占 hart）。
    if (a0 == 0 || !vm::user_ok(a0, 16, false)) { return -14; }
    lib::u8 ts[16]{};
    arch::copy_from_user(ts, a0, sizeof(ts));
    const lib::u64 sec  = rd_le64(ts + 0);
    const lib::u64 nsec = rd_le64(ts + 8);
    /* 上限 1 小时 + nsec 合法域检查：挡住"回绕成 584 年"的输入 */
    if (nsec >= 1'000'000'000ull || sec > 3600ull) { return -22; }
    const lib::u64 ticks = sec * 10'000'000ull + nsec / 100ull;     // 10 MHz 则 100 ns/tick
    const lib::u64 until = arch::read_time() + ticks;
    while (arch::read_time() < until) { sched::yield(); }
    //  没睡满也回 0？——不：v1 不用信号打断睡眠，所以走到这里就是睡满了。
    // `rem`（a1）只在被信号打断时才有意义，这里显式清零。
    if (a1 != 0 && vm::user_ok(a1, 16, true)) {
        const lib::u8 z[16]{};
        arch::copy_to_user(a1, z, sizeof(z));
    }
    return static_cast<lib::i64>(0);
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
    // 控制台 fd 没有能力对象（见 fd_has_cap）：EPERM，不假装收窄成功。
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


[[nodiscard]] lib::i64 do_ioctl(lib::u64 a0, lib::u64 a1, lib::u64 a2) noexcept
{
    //  B3 §6：白名单。没列入的一律 `-ENOTTY` 并留日志 —— A3 是测量项，
    // 日志里的 `req=` 就是"busybox 到底要什么"的一手答案。
    const auto me = proc::current();
    /* G2：所有 fd（含 0/1/2）都必须有真表项 */
    {
        const auto d = proc::fd_get(me, a0);
        if (!d.has_value() || !d.value().used) { return static_cast<lib::i64>(-9); }
    }
    const lib::u32 req = static_cast<lib::u32>(a1);
    switch (req) {
    case 0x5401u: return ioctl_tcgets(a2);          // TCGETS：零化的 termios
    case 0x5402u:                                   // TCSETS
    case 0x5403u:                                   // TCSETSW
    case 0x5404u:                                   // TCSETSF
        return ioctl_tcsets(a2);
    case 0x5413u: return ioctl_winsize(a2);         // TIOCGWINSZ：24x80
    case 0x540Fu: return ioctl_pgrp(me, a2);        // TIOCGPGRP：前台进程组 = 自己
    case 0x5410u:                                   // TIOCSPGRP：接受（无会话模型）
    case 0x540Eu:                                   // TIOCSCTTY
    case 0x5422u:                                   // TIOCNOTTY
        return static_cast<lib::i64>(0);
    case 0x541Bu: return ioctl_fionread(a2);        // FIONREAD：v1 不报告可读字节数
    default:
        lib::kprintf("[m0] ioctl: fd=%u req=0x%x -> ENOTTY\n",
                     static_cast<unsigned long>(a0), static_cast<unsigned long>(a1));
        return static_cast<lib::i64>(-25);
    }
    return 0;   // 不可达：上面每条路径都已 return
}


[[nodiscard]] lib::i64 ioctl_tcgets(lib::u64 a2) noexcept
{
    if (!vm::user_ok(a2, 60, true)) { return static_cast<lib::i64>(-14); }
    lib::u8 t[60]{};
    wr_le32(t + 12, 0x800Bu);
    arch::copy_to_user(a2, t, sizeof(t));
    return static_cast<lib::i64>(0);
}


[[nodiscard]] lib::i64 ioctl_tcsets(lib::u64 a2) noexcept
{
    if (!vm::user_ok(a2, 60, false)) { return static_cast<lib::i64>(-14); }
    return 0;             // 接受：v1 不建模终端属性（控制台就是控制台）
}


[[nodiscard]] lib::i64 ioctl_winsize(lib::u64 a2) noexcept
{
    if (!vm::user_ok(a2, 8, true)) { return static_cast<lib::i64>(-14); }
    lib::u8 ws[8]{};
    ws[0] = 24; ws[2] = 80;
    arch::copy_to_user(a2, ws, sizeof(ws));
    return static_cast<lib::i64>(0);
}


[[nodiscard]] lib::i64 ioctl_pgrp(proc::Pid me, lib::u64 a2) noexcept
{
    if (!vm::user_ok(a2, 4, true)) { return static_cast<lib::i64>(-14); }
    lib::u8 pg[4]{};
    wr_le32(pg, static_cast<lib::u32>(me));
    arch::copy_to_user(a2, pg, sizeof(pg));
    return static_cast<lib::i64>(0);
}


[[nodiscard]] lib::i64 ioctl_fionread(lib::u64 a2) noexcept
{
    if (!vm::user_ok(a2, 4, true)) { return static_cast<lib::i64>(-14); }
    lib::u8 z[4]{};
    arch::copy_to_user(a2, z, sizeof(z));
    return static_cast<lib::i64>(0);
}


} // namespace kernel::syscall
