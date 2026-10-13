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

/* U 态 `ecall` 的入口（由 `arch` 的钩子调用）。 */
void on_user_ecall(arch::Trap_frame& f) noexcept;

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
