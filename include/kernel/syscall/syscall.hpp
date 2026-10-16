#ifndef KERNEL_SYSCALL_SYSCALL_HPP
#define KERNEL_SYSCALL_SYSCALL_HPP

/* syscall：系统调用层（S3.1）。
 *
 * **编号用 riscv64 的真实值**（S5.3 以编号为主键；数值来自 t8 生成的
 * `docs/abi/riscv64-syscalls.tsv`，权威源是内核 UAPI 的 `asm-generic/unistd.h`）。*/

#include <kernel/arch/trap.hpp>
#include <kernel/ipc/channel.hpp>
#include <kernel/tcb/tcb.hpp>
#include <kernel/lib/types.hpp>

namespace kernel::syscall {

inline constexpr lib::u64 Nr_write  = 64;    // __NR_write
/* V10 */
inline constexpr lib::u64 Nr_clone  = 220;   // __NR_clone（riscv64 **没有** fork）
inline constexpr lib::u64 Nr_execve = 221;   // __NR_execve
inline constexpr lib::u64 Nr_wait4  = 260;   // __NR_wait4
/* V11 */
inline constexpr lib::u64 Nr_openat = 56;    // __NR_openat
inline constexpr lib::u64 Nr_close  = 57;    // __NR_close
inline constexpr lib::u64 Nr_read   = 63;    // __NR_read
/* V13 */
inline constexpr lib::u64 Nr_pipe2   = 59;    // __NR_pipe2（riscv64 **没有** `pipe`）
inline constexpr lib::u64 Nr_socketpair = 199;  // __NR_socketpair
inline constexpr lib::u64 Nr_sendmsg    = 211;  // __NR_sendmsg
inline constexpr lib::u64 Nr_recvmsg    = 212;  // __NR_recvmsg
inline constexpr lib::u64 Nr_sched_yield = 124; // __NR_sched_yield
/* B2：目录 */
inline constexpr lib::u64 Nr_getdents64 = 61;   // __NR_getdents64
inline constexpr lib::u64 Nr_newfstatat = 79;   // __NR_newfstatat
/* V13 / A1：信号 */
inline constexpr lib::u64 Nr_kill        = 129;  // __NR_kill
inline constexpr lib::u64 Nr_rt_sigaction  = 134; // __NR_rt_sigaction
inline constexpr lib::u64 Nr_rt_sigprocmask = 135; // __NR_rt_sigprocmask
inline constexpr lib::u64 Nr_rt_sigreturn  = 139; // __NR_rt_sigreturn
inline constexpr lib::u64 Nr_exit   = 93;    // __NR_exit
inline constexpr lib::u64 Nr_brk    = 214;   // __NR_brk
inline constexpr lib::u64 Nr_munmap = 215;   // __NR_munmap
inline constexpr lib::u64 Nr_mmap   = 222;   // __NR_mmap

/* ---- ★ V14/B3-1：由**真实 busybox 的 ENOSYS 报告**驱动补上的那一批 ----
 * 依据是实测：`busybox sh -c 'echo …'` 在我们内核上跑起来后，日志逐个报出
 * `ENOSYS nr=96 / 174 / 176 / 144 / 146 / 172 / 173 / 160 / 17 / 94`
 * —— 本清单就是那个报告的直接产物（不是预先猜的），见交付说明 §4。 */
inline constexpr lib::u64 Nr_getcwd        = 17;   // __NR_getcwd
inline constexpr lib::u64 Nr_dup           = 23;   // __NR_dup
inline constexpr lib::u64 Nr_dup3          = 24;   // __NR_dup3
inline constexpr lib::u64 Nr_fcntl         = 25;   // __NR_fcntl
inline constexpr lib::u64 Nr_ioctl         = 29;   // __NR_ioctl
inline constexpr lib::u64 Nr_lseek         = 62;   // __NR_lseek
inline constexpr lib::u64 Nr_readv         = 65;   // __NR_readv
inline constexpr lib::u64 Nr_writev        = 66;   // __NR_writev
inline constexpr lib::u64 Nr_fstat         = 80;   // __NR_fstat
inline constexpr lib::u64 Nr_exit_group    = 94;   // __NR_exit_group
inline constexpr lib::u64 Nr_set_tid_address = 96; // __NR_set_tid_address
inline constexpr lib::u64 Nr_clock_gettime = 113;  // __NR_clock_gettime
/* ★ F8（t8）：`busybox sleep` 走的是它（实测 ENOSYS nr=101）；t2 的静态画像当时没找到位点 */
inline constexpr lib::u64 Nr_nanosleep     = 101;  // __NR_nanosleep
inline constexpr lib::u64 Nr_uname         = 160;  // __NR_uname
inline constexpr lib::u64 Nr_getpid        = 172;  // __NR_getpid
inline constexpr lib::u64 Nr_getppid       = 173;  // __NR_getppid
inline constexpr lib::u64 Nr_utimensat     = 88;   // __NR_utimensat
inline constexpr lib::u64 Nr_prlimit64     = 261;  // __NR_prlimit64

/* ---- 本轮 第三波：可写目录面 + 页权限 + 线程信号 ----
 * 依据同上一批：`user/busybox` 的静态画像（这六项都有 `li a7,N; ecall` 位点）
 * 加上"让 busybox 自己报缺什么"。 */
inline constexpr lib::u64 Nr_mkdirat      = 34;    // __NR_mkdirat
inline constexpr lib::u64 Nr_unlinkat     = 35;    // __NR_unlinkat
inline constexpr lib::u64 Nr_chdir        = 49;    // __NR_chdir
inline constexpr lib::u64 Nr_tkill        = 130;   // __NR_tkill（musl 的 raise() 走它）
inline constexpr lib::u64 Nr_mprotect     = 226;   // __NR_mprotect
inline constexpr lib::u64 Nr_renameat2    = 276;   // __NR_renameat2
/* `ppoll` 是"按观测"补上的（B3-5）：`while read` 的管道循环里 busybox 实测报
 * `ENOSYS nr=73`，而 B3-3 的判据正需要那条循环。 */
inline constexpr lib::u64 Nr_ppoll        = 73;    // __NR_ppoll

/* U 态 `ecall` 的入口（由 `arch` 的钩子调用）。 */
void on_user_ecall(arch::Trap_frame& f) noexcept;

/* ★ F1（t8 的 blocker）：**U 态无法处理的异常**（页错误/非法指令/断点/访问故障）。
 *
 * 旧实现里这类异常一律 `panic("unhandled exception in S-mode")` —— 于是用户态一条
 * `sb zero,0(zero)`（musl 的 `a_crash()`）就能停掉整个系统（t8 100% 复现，`scause=0xf`）。
 * 现在按 Linux 的映射投信号并**终止该进程**，内核继续服务别人：
 *   13/15/12/1/5/7 → SIGSEGV(11)；2 → SIGILL(4)；3 → SIGTRAP(5)；0/4/6 → SIGBUS(7)。
 * **不返回**（`sched::exit_current`）。 */
void on_user_fault(arch::Trap_frame& f, lib::u64 scause, lib::u64 stval) noexcept;

/* 执行体的入口：把**自己 pid** 对应的用户空间装进 `satp` 并进用户态，**不返回**。
 * `clone` 出的子进程与引导起的第一个进程用的是同一个函数 ——
 * 它从 `tcb::user_data` 里读"我是谁"（`tcb` 不知道那格是 pid）。 */
void user_entry_fn() noexcept;

/* **每次返回用户态之前**：按当前进程装回它自己的地址空间。
 *  是每个 hart 一份 —— 上下文切换不会替你换它，
 * 而父子进程在同一个 hart 上交替时，这一步是必需的。 */
void switch_to_process(tcb::Id next) noexcept;

/* `exit` 的记录：**返回码是判据** —— 用户程序失败时会带非零码退出。 */
[[nodiscard]] bool     exit_happened() noexcept;
[[nodiscard]] lib::u64 last_exit_code() noexcept;

} // namespace kernel::syscall

#endif
