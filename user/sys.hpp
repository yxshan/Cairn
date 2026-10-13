#ifndef DSH_USER_SYS_HPP
#define DSH_USER_SYS_HPP

/* 用户程序的 syscall 包装（三个程序共用）。
 * 编号全部来自 `docs/abi/riscv64-syscalls.tsv`（权威源是内核 UAPI）。*/

using u64 = unsigned long;
using i64 = long;
using u32 = unsigned int;
using u8  = unsigned char;

namespace usr {

inline constexpr u64 Nr_write  = 64;
inline constexpr u64 Nr_exit   = 93;
inline constexpr u64 Nr_getpid = 172;
inline constexpr u64 Nr_brk    = 214;
inline constexpr u64 Nr_munmap = 215;
inline constexpr u64 Nr_clone  = 220;
inline constexpr u64 Nr_execve = 221;
inline constexpr u64 Nr_mmap   = 222;
inline constexpr u64 Nr_wait4  = 260;
inline constexpr u64 Nr_openat = 56;
inline constexpr u64 Nr_close  = 57;
inline constexpr u64 Nr_read   = 63;
inline constexpr u64 Nr_pipe2  = 59;
inline constexpr u64 Nr_socketpair = 199;
inline constexpr u64 Nr_sendmsg    = 211;
inline constexpr u64 Nr_recvmsg    = 212;
inline constexpr u64 Nr_sched_yield = 124;
inline constexpr u64 Nr_getdents64 = 61;
inline constexpr u64 Nr_newfstatat = 79;
inline constexpr u64 Nr_kill        = 129;
inline constexpr u64 Nr_rt_sigaction  = 134;
inline constexpr u64 Nr_rt_sigprocmask = 135;
inline constexpr u64 Nr_rt_sigreturn  = 139;

/* 信号编号（Linux generic） */
inline constexpr u64 SIGTERM = 15;
inline constexpr u64 SIGUSR1 = 10;
inline constexpr u64 SIGUSR2 = 12;
inline constexpr u64 SIG_DFL = 0;
inline constexpr u64 SIG_IGN = 1;

/* `struct sigaction`（riscv64 走 asm-generic 的非 `__ARCH_HAS_SA_RESTORER` 布局）：
 *   handler@0  sa_mask@8  sa_flags@16  sa_restorer@24  —— 共 32 字节 */
struct Sigaction {
    u64 handler; u64 mask; u32 flags; u32 pad; u64 restorer;
};
static_assert(sizeof(Sigaction) == 32, "sigaction 必须 32 字节");

inline constexpr u64 Prot_read  = 1;
inline constexpr u64 Prot_write = 2;
inline constexpr u64 Map_private   = 0x02;
inline constexpr u64 Map_anonymous = 0x20;

[[nodiscard]] inline i64 sys0(u64 nr) noexcept
{
    register u64 x17 asm("a7") = nr;
    register u64 x10 asm("a0");
    asm volatile("ecall" : "=r"(x10) : "r"(x17) : "memory");
    return static_cast<i64>(x10);
}

[[nodiscard]] inline i64 sys1(u64 nr, u64 a0) noexcept
{
    register u64 x10 asm("a0") = a0;
    register u64 x17 asm("a7") = nr;
    asm volatile("ecall" : "+r"(x10) : "r"(x17) : "memory");
    return static_cast<i64>(x10);
}

[[nodiscard]] inline i64 sys2(u64 nr, u64 a0, u64 a1) noexcept
{
    register u64 x10 asm("a0") = a0;
    register u64 x11 asm("a1") = a1;
    register u64 x17 asm("a7") = nr;
    asm volatile("ecall" : "+r"(x10) : "r"(x11), "r"(x17) : "memory");
    return static_cast<i64>(x10);
}

[[nodiscard]] inline i64 sys3(u64 nr, u64 a0, u64 a1, u64 a2) noexcept
{
    register u64 x10 asm("a0") = a0;
    register u64 x11 asm("a1") = a1;
    register u64 x12 asm("a2") = a2;
    register u64 x17 asm("a7") = nr;
    asm volatile("ecall" : "+r"(x10) : "r"(x11), "r"(x12), "r"(x17) : "memory");
    return static_cast<i64>(x10);
}

[[nodiscard]] inline i64 sys4(u64 nr, u64 a0, u64 a1, u64 a2, u64 a3) noexcept
{
    register u64 x10 asm("a0") = a0;
    register u64 x11 asm("a1") = a1;
    register u64 x12 asm("a2") = a2;
    register u64 x13 asm("a3") = a3;
    register u64 x17 asm("a7") = nr;
    asm volatile("ecall"
                 : "+r"(x10)
                 : "r"(x11), "r"(x12), "r"(x13), "r"(x17)
                 : "memory");
    return static_cast<i64>(x10);
}

[[nodiscard]] inline i64 sys6(u64 nr, u64 a0, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5) noexcept
{
    register u64 x10 asm("a0") = a0;
    register u64 x11 asm("a1") = a1;
    register u64 x12 asm("a2") = a2;
    register u64 x13 asm("a3") = a3;
    register u64 x14 asm("a4") = a4;
    register u64 x15 asm("a5") = a5;
    register u64 x17 asm("a7") = nr;
    asm volatile("ecall"
                 : "+r"(x10)
                 : "r"(x11), "r"(x12), "r"(x13), "r"(x14), "r"(x15), "r"(x17)
                 : "memory");
    return static_cast<i64>(x10);
}

inline void write_str(const char* s) noexcept
{
    u64 n = 0;
    while (s[n] != 0) { ++n; }
    (void)sys3(Nr_write, 1, reinterpret_cast<u64>(s), n);
}

inline void write_num(u64 v) noexcept
{
    char buf[24]{};
    unsigned k = 0;
    if (v == 0) { buf[k++] = '0'; }
    char tmp[24]{};
    unsigned t = 0;
    while (v > 0) { tmp[t++] = static_cast<char>('0' + v % 10); v /= 10; }
    while (t > 0) { buf[k++] = tmp[--t]; }
    (void)sys3(Nr_write, 1, reinterpret_cast<u64>(buf), k);
}

} // namespace usr

#endif
