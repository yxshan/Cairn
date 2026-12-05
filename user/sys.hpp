#ifndef CAIRN_USER_SYS_HPP
#define CAIRN_USER_SYS_HPP
/** @brief 用户程序的 syscall 包装与最小工具（共用；@see `docs/abi/riscv64-syscalls.tsv`）。
 * @resp    提供 `sys0`..`sys6` 的 ecall 包装、写字符串/数字/十六进制的工具、信号 ABI 的实测结构布局、以及 U 态浮点读写。
 * @nonresp 不解释任何系统调用的语义（那是内核侧），也不判断某个编号在本内核是否已实现；未实现的编号原样回 -ENOSYS。
 * @onfail  失败一律以负的 -errno 返回；本层不检查、不重试、不打印 —— 调用方必须自己看返回值。 */
using u64 = unsigned long;
using i64 = long;
using u32 = unsigned int;
using u8  = unsigned char;
// `usr` 命名空间：所有用户程序共用的最小接口面（编号 + 结构布局 + ecall 包装）。
namespace usr {
// ecall 的寄存器约定（所有 `sysN` 共用）：`a7` 放调用号，参数从 `a0` 起连续摆，返回值也在 `a0`。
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
// 本 OS 的扩展（参见 ADR-0024；编号表见 docs/abi/extensions.tsv）。
// 掩码打包成一个 32 位字：低 16 位 = 专属权利，次 8 位 = 通用位。
inline constexpr u64 Nr_cap_rights_limit = 1000;
inline constexpr u64 Nr_cap_rights_get   = 1001;
inline constexpr u64 Nr_spawn_fds        = 1002;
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
inline constexpr u64 Nr_setpgid       = 154;
inline constexpr u64 Nr_getpgid       = 155;
// 下面这批编号的来源：让 busybox 自己报 `ENOSYS nr=N`，那个 N 就是下一个要补的调用 —— 不预先猜缺什么。
// V14/B3-1：由真实 busybox 的 ENOSYS 报告驱动补上的那一批（@see docs/v1/子代理-v14-B3-任务单.md）。
inline constexpr u64 Nr_getcwd         = 17;
inline constexpr u64 Nr_dup            = 23;
inline constexpr u64 Nr_dup3           = 24;
inline constexpr u64 Nr_fcntl          = 25;
inline constexpr u64 Nr_ioctl          = 29;
inline constexpr u64 Nr_lseek          = 62;
inline constexpr u64 Nr_readv          = 65;
inline constexpr u64 Nr_writev         = 66;
inline constexpr u64 Nr_fstat          = 80;
inline constexpr u64 Nr_fsync          = 82;
inline constexpr u64 Nr_exit_group     = 94;
inline constexpr u64 Nr_set_tid_address = 96;
inline constexpr u64 Nr_clock_gettime  = 113;
inline constexpr u64 Nr_uname          = 160;
inline constexpr u64 Nr_getppid        = 173;
inline constexpr u64 Nr_prlimit64      = 261;
inline constexpr u64 Nr_utimensat      = 88;
// F8（t8）：`busybox sleep` 走的就是它（实测 ENOSYS nr=101，@see docs/v1/子代理-t8-独立验证.md）。
inline constexpr u64 Nr_nanosleep      = 101;
// 范围外 / Deny：用来验"三态"（成功 / -EPERM / -ENOSYS）里的 Deny 那一态。
inline constexpr u64 Nr_setuid         = 146;
inline constexpr u64 Nr_umask          = 166;

// 第三波补的：可写目录面（`mkdirat`/`unlinkat`/`chdir`/`renameat2`，@see docs/abi/riscv64-syscalls.tsv）、页权限、线程信号。
inline constexpr u64 Nr_mkdirat        = 34;
inline constexpr u64 Nr_unlinkat       = 35;
inline constexpr u64 Nr_chdir          = 49;
inline constexpr u64 Nr_tkill          = 130;
inline constexpr u64 Nr_mprotect       = 226;
inline constexpr u64 Nr_renameat2      = 276;
inline constexpr u64 Nr_ppoll          = 73;

// `ioctl` 的白名单请求码：白名单内回 0，白名单外必须回 -ENOTTY（而不是假装成功）。
inline constexpr u64 TCGETS     = 0x5401;
inline constexpr u64 TIOCGWINSZ = 0x5413;

// 信号编号（Linux generic 的取值）。
inline constexpr u64 SIGTERM = 15;
inline constexpr u64 SIGUSR1 = 10;
inline constexpr u64 SIGUSR2 = 12;
inline constexpr u64 SIGPIPE = 13;
inline constexpr u64 SIG_DFL = 0;
inline constexpr u64 SIG_IGN = 1;

// 信号掩码位：`sa_flags` 的判据用得到 —— 挑一个可辨识的值写进去，回读必须逐位相等。
inline constexpr u64 SA_NODEFER = 0x4000'0000ull;
// @brief musl 的用户态 `struct sigaction`（riscv64，实测布局）：`sa_handler@0`、
//        `sa_mask@8`（128 字节）、`sa_flags@136`（int）、sa_restorer@144（无反引号，避免与上面的 token 混同）。
// @invariant 布局依据是 `objdump -d user/busybox` 里 `__libc_sigaction` 的那条 `lw a4,136(a5)` 读 flags
//        —— 136 = 8 + 128；而且这个结构不是内核收到的那个（内核侧见 `Ksigaction`）。
// @warning 下面的 `static_assert` 把大小与偏移钉住了：改字段就必须同时改断言，否则编译不过。
struct Sigaction {
    u64 handler;
    u64 mask[16];
    u32 flags;
    u32 pad;
    u64 restorer;
};
static_assert(sizeof(Sigaction) == 152, "musl 的用户态 sigaction 必须 152 字节");
static_assert(__builtin_offsetof(Sigaction, flags) == 136, "sa_flags 必须在 136");
// @brief `rt_sigaction` 真正收到的那个结构（musl 的 `__libc_sigaction` 构造出来的内核侧结构，实测）：
//        `handler@0`、`sa_flags@8`、`sa_mask@16`，共 24 字节，且没有 `sa_restorer` 字段。
// @warning 直接调 syscall 时用这个，不要用 `Sigaction`；第四个参数 `sigsetsize` 传 8
//        （不是 8 会回 -EINVAL，`b3` 与 `init` 的 v14c 判据都盯着这一条）。
struct Ksigaction {
    u64 handler; u64 flags; u64 mask;
};
static_assert(sizeof(Ksigaction) == 24, "内核侧 ksa 必须 24 字节");
inline constexpr u64 Sigset_size = 8;
// 内核提供的信号返回蹦床页（内容是 `addi a7,zero,139; ecall`）：处理器 `ret` 之后落到这里，
// 内核把它设成 `ra`，由这两条指令发起 `rt_sigreturn`。
// @warning 用户侧不提供蹦床（真实 musl 也不传 `sa_restorer`），所以这一页必须是内核映射的。
inline constexpr u64 Rt_sigreturn_trampoline = 0x00F0'0000ull;
// 内存保护的三个位 + 两个 `mmap` 位（本内核只支持匿名私有映射）。
inline constexpr u64 Prot_read  = 1;
inline constexpr u64 Prot_write = 2;
inline constexpr u64 Map_private   = 0x02;
inline constexpr u64 Map_anonymous = 0x20;
// @brief 无参数 ecall 的包装（如 `getpid`）；@param[in] nr 调用号；@return `a0`，负数是 -errno。
[[nodiscard]] inline i64 sys0(u64 nr) noexcept
{
    register u64 x17 asm("a7") = nr;
    register u64 x10 asm("a0");
    asm volatile("ecall" : "=r"(x10) : "r"(x17) : "memory");
    return static_cast<i64>(x10);
}
// ecall 包装：1 个参数放 `a0`；返回值与 errno 约定同 `sys0`。
[[nodiscard]] inline i64 sys1(u64 nr, u64 a0) noexcept
{
    register u64 x10 asm("a0") = a0;
    register u64 x17 asm("a7") = nr;
    asm volatile("ecall" : "+r"(x10) : "r"(x17) : "memory");
    return static_cast<i64>(x10);
}
// ecall 包装：2 个参数放 `a0`、`a1`；返回值与 errno 约定同 `sys0`。
[[nodiscard]] inline i64 sys2(u64 nr, u64 a0, u64 a1) noexcept
{
    register u64 x10 asm("a0") = a0;
    register u64 x11 asm("a1") = a1;
    register u64 x17 asm("a7") = nr;
    asm volatile("ecall" : "+r"(x10) : "r"(x11), "r"(x17) : "memory");
    return static_cast<i64>(x10);
}
// ecall 包装：3 个参数放 `a0`..`a2`；返回值与 errno 约定同 `sys0`。
[[nodiscard]] inline i64 sys3(u64 nr, u64 a0, u64 a1, u64 a2) noexcept
{
    register u64 x10 asm("a0") = a0;
    register u64 x11 asm("a1") = a1;
    register u64 x12 asm("a2") = a2;
    register u64 x17 asm("a7") = nr;
    asm volatile("ecall" : "+r"(x10) : "r"(x11), "r"(x12), "r"(x17) : "memory");
    return static_cast<i64>(x10);
}
// ecall 包装：4 个参数放 `a0`..`a3`；返回值与 errno 约定同 `sys0`。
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
// ecall 包装：6 个参数放 `a0`..`a5` —— 本文件只给这一个开 6 个参数（`mmap` 需要），所以没有 `sys5`。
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
// @brief 写一个 NUL 结尾的字符串到 fd 1；@param[in] s 字符串首地址；@pre `s` 必须以 NUL 结尾。
inline void write_str(const char* s) noexcept
{
    u64 n = 0;
    while (s[n] != 0) { ++n; }
    (void)sys3(Nr_write, 1, reinterpret_cast<u64>(s), n);
}
// @brief 以十进制写一个 `u64` 到 fd 1（自带缓冲，不分配）；@param[in] v 要打印的数。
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
// @brief 以 `0x` 前缀的 16 位十六进制写一个 `u64` 到 fd 1；@param[in] v 要打印的数。
inline void write_hex(u64 v) noexcept
{
    char buf[19] = { '0', 'x' };
    for (unsigned i = 0; i < 16; ++i) {
        const u64 nib = (v >> ((15u - i) * 4u)) & 0xFull;
        buf[2 + i] = static_cast<char>(nib < 10 ? ('0' + nib) : ('a' + (nib - 10)));
    }
    (void)sys3(Nr_write, 1, reinterpret_cast<u64>(buf), 18);
}
// U 态浮点的读写工具（ADR-0020 的验收用，t6：@see docs/adr/0020-浮点进入trap帧.md）。
// 用内联汇编直接读写 `f8` 与 `fcsr`，而不是靠 C++ 的 `double`，理由有三条：
//   · `double` 的计算是否落到 F 寄存器取决于编译器（`-mabi=lp64` 下尤其要看运气），
//     而验收需要"确实碰了 F 寄存器"这件事是确定的；
//   · `f8` 是 callee-saved，所以它的值跨一次系统调用（= 一次 trap 的保存/恢复）
//     与跨一次 fork（帧整份拷贝）都应当原样保留；
//   · `fcsr` 的动态舍入模式（`frm`，位 5–7）是"帧必须含 fcsr"那一条的直接判据
//     （musl 的 `fesetround()` 写的就是它）。
// @note `Fp_bits_42` = 0x4045'0000'0000'0000，是 42.0 的 IEEE-754 双精度位模式。
// @warning 这四个函数只碰 `f8` 与 `fcsr`；`fp_write_frm` 整写 `fcsr`，会连带清掉那一次的浮点 flags，
//     所以验收里只在写完之后立刻读回 `frm`。
// @see docs/v1/子代理-v14-A1-浮点审计.md（浮点帧的实测记录）。
inline constexpr u64 Fp_bits_42 = 0x4045'0000'0000'0000ull;
// @brief 读 `f8` 的原始位模式（`fmv.x.d`）；@return 64 位位模式，不做浮点解释。
[[nodiscard]] inline u64 fp_read_f8() noexcept
{
    u64 out = 0;
    asm volatile("fmv.x.d %0, f8" : "=r"(out));
    return out;
}
// @brief 把 64 位位模式写进 `f8`（`fmv.d.x`）；@warning 只碰 `f8`，用于"跨 trap 保留"的判据。
inline void fp_write_f8(u64 bits) noexcept
{
    asm volatile("fmv.d.x f8, %0" ::"r"(bits) : "f8");
}
// @brief 读 `fcsr.frm`（动态舍入模式，位 5–7）；@return 0..7（0 = 就近舍入，1 = 向零舍入）。
[[nodiscard]] inline u64 fp_read_frm() noexcept
{
    u64 v = 0;
    asm volatile("csrr %0, fcsr" : "=r"(v));
    return (v >> 5) & 7ull;
}
// @brief 写 `fcsr.frm`；@warning 这是整写 `fcsr`，会连带清掉浮点 flags，只用于验收。
inline void fp_write_frm(u64 frm) noexcept
{
    asm volatile("csrw fcsr, %0" ::"r"(frm << 5) : "memory");
}

} // namespace usr

#endif
