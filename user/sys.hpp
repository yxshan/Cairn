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

/* ---- ★ V14/B3-1：由真实 busybox 的 ENOSYS 报告驱动补上的那一批 ---- */
inline constexpr u64 Nr_getcwd         = 17;
inline constexpr u64 Nr_dup            = 23;
inline constexpr u64 Nr_dup3           = 24;
inline constexpr u64 Nr_fcntl          = 25;
inline constexpr u64 Nr_ioctl          = 29;
inline constexpr u64 Nr_lseek          = 62;
inline constexpr u64 Nr_readv          = 65;
inline constexpr u64 Nr_writev         = 66;
inline constexpr u64 Nr_fstat          = 80;
inline constexpr u64 Nr_exit_group     = 94;
inline constexpr u64 Nr_set_tid_address = 96;
inline constexpr u64 Nr_clock_gettime  = 113;
inline constexpr u64 Nr_uname          = 160;
inline constexpr u64 Nr_getppid        = 173;
inline constexpr u64 Nr_prlimit64      = 261;
inline constexpr u64 Nr_utimensat      = 88;
/* ★ F8（t8）：`busybox sleep` 走的就是它（实测 ENOSYS nr=101） */
inline constexpr u64 Nr_nanosleep      = 101;
/* 范围外/Deny（用来验三态） */
inline constexpr u64 Nr_setuid         = 146;
inline constexpr u64 Nr_umask          = 166;

/* 本轮 第三波：可写目录面 / 页权限 / 线程信号 */
inline constexpr u64 Nr_mkdirat        = 34;
inline constexpr u64 Nr_unlinkat       = 35;
inline constexpr u64 Nr_chdir          = 49;
inline constexpr u64 Nr_tkill          = 130;
inline constexpr u64 Nr_mprotect       = 226;
inline constexpr u64 Nr_renameat2      = 276;
inline constexpr u64 Nr_ppoll          = 73;

/* `ioctl` 的白名单请求码 */
inline constexpr u64 TCGETS     = 0x5401;
inline constexpr u64 TIOCGWINSZ = 0x5413;

/* 信号编号（Linux generic） */
inline constexpr u64 SIGTERM = 15;
inline constexpr u64 SIGUSR1 = 10;
inline constexpr u64 SIGUSR2 = 12;
inline constexpr u64 SIGPIPE = 13;
inline constexpr u64 SIG_DFL = 0;
inline constexpr u64 SIG_IGN = 1;

/* 信号掩码位（`sa_flags` 的判据用得到：挑一个可辨识的值，回读必须逐位相等） */
inline constexpr u64 SA_NODEFER = 0x4000'0000ull;

/* musl 的用户态 `struct sigaction`（riscv64，实测布局）：
 *   sa_handler@0、sa_mask@8（128 字节）、sa_flags@136（int）、sa_restorer@144
 * 依据：`objdump -d user/busybox` 的 `__libc_sigaction` 里有一条 `lw a4,136(a5)`
 * 读 flags —— 136 = 8 + 128。这个结构不是内核收到的那个（见 `Ksigaction`）。 */
struct Sigaction {
    u64 handler;
    u64 mask[16];
    u32 flags;
    u32 pad;
    u64 restorer;
};
static_assert(sizeof(Sigaction) == 152, "musl 的用户态 sigaction 必须 152 字节");
static_assert(__builtin_offsetof(Sigaction, flags) == 136, "sa_flags 必须在 136");

/* `rt_sigaction` 真正收到的那个结构（musl 的 `__libc_sigaction` 构造出来的内核侧
 * 结构，实测）：handler@0、sa_flags@8、sa_mask@16，共 24 字节，且没有 sa_restorer
 * 字段；第四个参数 sigsetsize 传 8。直接调 syscall 时用这个，不要用 `Sigaction`。 */
struct Ksigaction {
    u64 handler; u64 flags; u64 mask;
};
static_assert(sizeof(Ksigaction) == 24, "内核侧 ksa 必须 24 字节");
inline constexpr u64 Sigset_size = 8;

/* 内核提供的信号返回蹦床页：`addi a7,zero,139; ecall`。
 * 处理器 `ret` 之后落到这里（内核把它设成 ra），由它发起 rt_sigreturn。 */
inline constexpr u64 Rt_sigreturn_trampoline = 0x00F0'0000ull;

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

inline void write_hex(u64 v) noexcept
{
    char buf[19] = { '0', 'x' };
    for (unsigned i = 0; i < 16; ++i) {
        const u64 nib = (v >> ((15u - i) * 4u)) & 0xFull;
        buf[2 + i] = static_cast<char>(nib < 10 ? ('0' + nib) : ('a' + (nib - 10)));
    }
    (void)sys3(Nr_write, 1, reinterpret_cast<u64>(buf), 18);
}

/* ---- ADR-0020：U 态浮点（t6 的验收用）----
 *
 * 用内联汇编直接读写 **f8** 与 **fcsr**，而不是靠 C++ 的 `double`：
 *   · `double` 的计算是否落到 F 寄存器**取决于编译器**（`-mabi=lp64` 下尤其要看运气），
 *     而验收需要"**确实**碰了 F 寄存器"这件事是确定的；
 *   · `f8` 是 callee-saved ⇒ 它的值跨一次系统调用（= 一次 trap 的保存/恢复）
 *     与跨一次 fork（帧整份拷贝）应当**原样保留**；
 *   · `fcsr` 的动态舍入模式（`frm`，位 5–7）是"帧必须含 fcsr"那一条的直接判据
 *     （musl 的 `fesetround()` 写的就是它）。
 *
 * 0x4045'0000'0000'0000 = 42.0 的 IEEE-754 双精度位模式。 */
inline constexpr u64 Fp_bits_42 = 0x4045'0000'0000'0000ull;

[[nodiscard]] inline u64 fp_read_f8() noexcept
{
    u64 out = 0;
    asm volatile("fmv.x.d %0, f8" : "=r"(out));
    return out;
}

inline void fp_write_f8(u64 bits) noexcept
{
    asm volatile("fmv.d.x f8, %0" ::"r"(bits) : "f8");
}

[[nodiscard]] inline u64 fp_read_frm() noexcept
{
    u64 v = 0;
    asm volatile("csrr %0, fcsr" : "=r"(v));
    return (v >> 5) & 7ull;
}

inline void fp_write_frm(u64 frm) noexcept
{
    asm volatile("csrw fcsr, %0" ::"r"(frm << 5) : "memory");
}

} // namespace usr

#endif
