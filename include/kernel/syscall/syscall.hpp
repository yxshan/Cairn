#ifndef KERNEL_SYSCALL_SYSCALL_HPP
#define KERNEL_SYSCALL_SYSCALL_HPP

/**
 * @brief syscall：系统调用层 —— 编号表、U 态入口、异常转信号与返回用户态。
 *
 * @resp    给出本内核实现的系统调用编号；处理 U 态的 `ecall`；把 U 态无法处理的异常
 *          按 Linux 的映射转成信号并终止该进程；在每次返回用户态之前装回当前进程的
 *          地址空间；并记录 `exit` 的状态。
 * @nonresp 不实现各系统调用的语义主体：文件、进程、能力的实际操作在各自模块里，
 *          本层只做参数解析、授权检查与错误码翻译。
 * @onfail  失败按系统调用约定返回负 errno；用户态异常则终止该进程而不是拖垮内核。
 *
 * @note 编号用 riscv64 的真实值（以编号为主键的清单参见 S5.3；数值来自随附的
 *       ABI 表 `docs/abi/riscv64-syscalls.tsv`，权威源是内核 UAPI 的
 *       `asm-generic/unistd.h`）。
 */

#include <kernel/arch/trap.hpp>
#include <kernel/ipc/channel.hpp>
#include <kernel/tcb/tcb.hpp>
#include <kernel/lib/types.hpp>

namespace kernel::syscall {

inline constexpr lib::u64 Nr_write  = 64;    // __NR_write
/** @brief 进程类（参见 V10）*/
inline constexpr lib::u64 Nr_clone  = 220;   // __NR_clone（riscv64 **没有** fork）
inline constexpr lib::u64 Nr_execve = 221;   // __NR_execve
inline constexpr lib::u64 Nr_wait4  = 260;   // __NR_wait4
/** @brief 文件类（参见 V11）*/
inline constexpr lib::u64 Nr_openat = 56;    // __NR_openat
inline constexpr lib::u64 Nr_close  = 57;    // __NR_close
inline constexpr lib::u64 Nr_read   = 63;    // __NR_read
/** @brief 通道与管道（参见 V13）*/
inline constexpr lib::u64 Nr_pipe2   = 59;    // __NR_pipe2（riscv64 **没有** `pipe`）
inline constexpr lib::u64 Nr_socketpair = 199;  // __NR_socketpair
inline constexpr lib::u64 Nr_sendmsg    = 211;  // __NR_sendmsg
inline constexpr lib::u64 Nr_recvmsg    = 212;  // __NR_recvmsg
inline constexpr lib::u64 Nr_sched_yield = 124; // __NR_sched_yield
/** @brief B2：目录 */
inline constexpr lib::u64 Nr_getdents64 = 61;   // __NR_getdents64
inline constexpr lib::u64 Nr_newfstatat = 79;   // __NR_newfstatat
/** @brief 信号类（参见 V13 与 A1）*/
inline constexpr lib::u64 Nr_kill        = 129;  // __NR_kill
inline constexpr lib::u64 Nr_rt_sigaction  = 134; // __NR_rt_sigaction
inline constexpr lib::u64 Nr_rt_sigprocmask = 135; // __NR_rt_sigprocmask
inline constexpr lib::u64 Nr_rt_sigreturn  = 139; // __NR_rt_sigreturn
inline constexpr lib::u64 Nr_exit   = 93;    // __NR_exit
inline constexpr lib::u64 Nr_brk    = 214;   // __NR_brk
inline constexpr lib::u64 Nr_munmap = 215;   // __NR_munmap
inline constexpr lib::u64 Nr_mmap   = 222;   // __NR_mmap

//  ---- 由真实 busybox 的 ENOSYS 报告驱动补上的那一批（参见 V14 与 B3-1）----
// 依据是实测：`busybox sh -c 'echo …'` 在本内核上跑起来后，日志逐个报出
// `ENOSYS nr=96 / 174 / 176 / 144 / 146 / 172 / 173 / 160 / 17 / 94`
// —— 本清单就是那个报告的直接产物（不是预先猜的），见交付说明 §4。
inline constexpr lib::u64 Nr_getcwd        = 17;   // __NR_getcwd
inline constexpr lib::u64 Nr_dup           = 23;   // __NR_dup
inline constexpr lib::u64 Nr_dup3          = 24;   // __NR_dup3
inline constexpr lib::u64 Nr_fcntl         = 25;   // __NR_fcntl
inline constexpr lib::u64 Nr_ioctl         = 29;   // __NR_ioctl
inline constexpr lib::u64 Nr_lseek         = 62;   // __NR_lseek
inline constexpr lib::u64 Nr_readv         = 65;   // __NR_readv
inline constexpr lib::u64 Nr_writev        = 66;   // __NR_writev
inline constexpr lib::u64 Nr_fstat         = 80;   // __NR_fstat
inline constexpr lib::u64 Nr_fsync         = 82;   // __NR_fsync
inline constexpr lib::u64 Nr_exit_group    = 94;   // __NR_exit_group
inline constexpr lib::u64 Nr_set_tid_address = 96; // __NR_set_tid_address
inline constexpr lib::u64 Nr_clock_gettime = 113;  // __NR_clock_gettime
/** @brief `busybox sleep` 走的是它（实测 ENOSYS nr=101，参见 F8 与 t8）；
 * 静态画像当时没找到这个位点（参见 t2）。 */
inline constexpr lib::u64 Nr_nanosleep     = 101;  // __NR_nanosleep
inline constexpr lib::u64 Nr_uname         = 160;  // __NR_uname
inline constexpr lib::u64 Nr_setpgid       = 154;  // __NR_setpgid
inline constexpr lib::u64 Nr_getpgid       = 155;  // __NR_getpgid
inline constexpr lib::u64 Nr_getpid        = 172;  // __NR_getpid
inline constexpr lib::u64 Nr_getppid       = 173;  // __NR_getppid
inline constexpr lib::u64 Nr_utimensat     = 88;   // __NR_utimensat
inline constexpr lib::u64 Nr_prlimit64     = 261;  // __NR_prlimit64

// ---- 本 OS 的扩展（参见 ADR-0024；编号表见 docs/abi/extensions.tsv）----
// 号放 1000+：Linux 的号段已用到 469，而 riscv 的 arch-specific 段只有 244+14/+15
// （244+16=260 会撞 wait4）。因此借 Linux 的任何一个号，都会在将来撞上它的语义。
// 注意：掩码打包成一个 32 位字：低 16 位 = 专属权利，次 8 位 = 通用位（与 mask_of 对称）。
inline constexpr lib::u64 Nr_cap_rights_limit = 1000;  // 本 OS 扩展：单调收窄 fd 的权利
inline constexpr lib::u64 Nr_cap_rights_get   = 1001;  // 本 OS 扩展：读回 fd 的权利
inline constexpr lib::u64 Nr_spawn_fds        = 1002;

//  ---- 本轮 第三波：可写目录面 + 页权限 + 线程信号 ----
// 依据同上一批：`user/busybox` 的静态画像（这六项都有 `li a7,N; ecall` 位点）
// 加上"让 busybox 自己报缺什么"。
inline constexpr lib::u64 Nr_mkdirat      = 34;    // __NR_mkdirat
inline constexpr lib::u64 Nr_unlinkat     = 35;    // __NR_unlinkat
inline constexpr lib::u64 Nr_chdir        = 49;    // __NR_chdir
inline constexpr lib::u64 Nr_tkill        = 130;   // __NR_tkill（musl 的 raise() 走它）
inline constexpr lib::u64 Nr_mprotect     = 226;   // __NR_mprotect
inline constexpr lib::u64 Nr_renameat2    = 276;   // __NR_renameat2
/** @brief `ppoll` 是"按观测"补上的（B3-5）：`while read` 的管道循环里 busybox 实测报
 * `ENOSYS nr=73`，而 B3-3 的判据正需要那条循环。 */
inline constexpr lib::u64 Nr_ppoll        = 73;    // __NR_ppoll

/**
 * @brief U 态 `ecall` 的入口（由 `arch` 的钩子调用）。
 * @param[in,out] f 陷入时的寄存器现场：返回值按调用约定写回 `f.x[10]`。
 * @note 返回的是负 errno，而不是普通的失败标志 —— 这是系统调用的约定。
 */
void on_user_ecall(arch::Trap_frame& f) noexcept;
// 当前帧即将返回 U 态，允许投递待决信号。
void on_user_resume() noexcept;

/** @brief U 态无法处理的异常（页错误/非法指令/断点/访问故障）的落点。
 * @note 为什么需要它（参见 F1；阻塞点来自 t8）：
 *
 * 旧实现里这类异常一律 `panic("unhandled exception in S-mode")` —— 于是用户态一条
 * `sb zero,0(zero)`（musl 的 `a_crash()`）就能停掉整个系统
 * （100% 复现，`scause=0xf`；参见 t8）。
 * 现在按 Linux 的映射投信号并终止该进程，内核继续服务别人：
 *   13/15/12/1/5/7 映射到 SIGSEGV(11)；2 映射到 SIGILL(4)；3 映射到 SIGTRAP(5)；
 *   0/4/6 映射到 SIGBUS(7)。
 * 不返回（`sched::exit_current`）。 */
void on_user_fault(arch::Trap_frame& f, lib::u64 scause, lib::u64 stval) noexcept;

/**
 * @brief 崩溃路径的机器可读出口：把崩溃现场装进定长记录并先走 virtio-serial。
 *
 * @note 由 `lib::panic` 的 sink 调用（组合根在 `boot_seq` 里安装），所以它读的
 *       只有"已经保存下来的东西"：CSR 是硬件在陷入时写好的，pid/tid 来自
 *       `proc` 与 `tcb` 的当前值 —— 这里不碰陷入帧，也不指望任何寄存器还活着。
 * @note 顺序契约：本函数（落地 `panic_rec` + emerg 一行）必须在控制台输出之前。
 * @warning 不能分配、不能等锁、不能依赖 `lib` 的输出：崩溃时那些都可能已经坏了。
 */
void on_panic() noexcept;

/**
 * @brief 执行体的入口：把自己的用户空间装进 `satp` 并进用户态。不返回。
 * @note `clone` 出的子进程与引导起的第一个进程走的是同一个函数 ——
 *       它从 `tcb::user_data` 里读"我是谁"（`tcb` 不知道那格是 pid）。
 * @warning 进入用户态之后只有陷入或系统调用才会回到内核，返回路径不存在。
 */
void user_entry_fn() noexcept;

/**
 * @brief 每次返回用户态之前：按当前进程装回它自己的地址空间。
 * @param[in] next 即将被切上的执行体。
 * @note 它是切换钩子（见 `sched::register_switch_hook`）：`satp` 是每个 hart 一份，
 *       上下文切换不会替你换它，而父子进程在同一个 hart 上交替时这一步是必需的。
 * @warning 钩子运行时 `tcb::current()` 还是旧的那个，所以目标必须用参数传进来。
 */
void switch_to_process(tcb::Id next) noexcept;

//  `exit` 的记录：返回码是判据 —— 用户程序失败时会带非零码退出。
// 判定"已经退出过"与取返回码是两个入口：只看其一都不足以判断成败。
/// @brief 是否已经发生过一次 `exit`（验收用）。
[[nodiscard]] bool     exit_happened() noexcept;
/// @brief 最近一次 `exit` 的返回码。
/// @brief 最近一次 `exit` 的返回码。
[[nodiscard]] lib::u64 last_exit_code() noexcept;

} // namespace kernel::syscall

#endif
