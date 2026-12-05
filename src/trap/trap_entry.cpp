/**
 * @brief trap 的 C++ 侧入口：panic / 用户态故障 / 进程切换 / 用户态入口 / 退出码。
 * @resp   把 `src/arch/riscv64/` 的 trap 汇编转交给 C++ 时需要的几个入口与状态。
 * @nonresp 不是 syscall —— 文件名与目录（`src/trap/`）反映它真正的模块。
 *           也不做分派：分表调度在 `src/syscall/syscall.cpp` 的 `on_user_ecall` 里。
 * @onfail 语义不符时由 `make test` 与 `gate-audit` 报红，不降级为警告。
 * @note   从 `syscall.cpp` 搬出来是为了消掉那个文件的 Divergent Change
 *         （它同时承载 syscall 分派、trap 入口、fd 实现、进程管理好几件事）。
 */
/**
 * @brief 系统调用面的组合根：U 态 `ecall` 的分派表 + U 态故障的处理策略。
 *
 * 这里同时是若干约定的落地处，那些约定是跨模块的，写在一个调用点上就会各写各的：
 *   · 用户内存的校验口径（`vm::user_ok`，见 `fd_write`/`fd_read`）；
 *   · fd 表语义（0/1/2 是真表项、`dup` 共享打开文件描述、`FD_CLOEXEC` 的兑现时机）；
 *   · `execve` 的地址空间更替顺序与 `argv`/`envp`/`auxv` 的栈上布局；
 *   · errno 的取值来源（为什么是这一个 errno，而不是"随便一个失败"）。
 *
 * @resp    分派 `ecall` 的编号到具体实现；实现进程启动与替换、等待子进程、信号投递
 *          与整套文件描述符操作；
 *          把内核侧的失败翻译成 errno；在返回用户态之前投递待决信号。
 * @nonresp 页表的构造与映射规则、ELF 的解析、调度策略、进程表本身的增删、
 *          文件系统与通道的内部语义 —— 本模块只调用它们。
 * @onfail  用户侧的失败一律以负 errno 回到 a0，不 panic 内核；无法在用户态解决的
 *          异常（如 U 态页错误）投信号并终止该进程，内核继续跑。
 *          内核自身的不变式（如 trap 栈水位）用 `KASSERT` 当场失败，不静默降级。
 * @irq     只允许在陷入上下文调用：本文件的函数会读写陷入帧，并且可能让出执行体。
 * @see ADR-0021
 */

#include <kernel/arch/csr.hpp>     // 崩溃记录的 CSR 字段（scause / stval / sepc / satp）
#include <kernel/arch/mem.hpp>
#include <kernel/arch/timer.hpp>   // `AT_RANDOM` 的熵源（read_time）
#include <kernel/dev/trace.hpp>    // 结构化事件与崩溃记录（L3 / L2）
#include <kernel/lib/assert.hpp>
#include <kernel/lib/console.hpp>
#include <kernel/sched/sched.hpp>
#include <kernel/fs/fs.hpp>
#include <kernel/proc/proc.hpp>
#include <kernel/vm/address_space.hpp>
#include <kernel/vm/core_argblock.hpp>
#include <kernel/vm/elf.hpp>
#include <kernel/syscall/syscall.hpp>
#include <kernel/vm/addr.hpp>




namespace kernel::syscall {

constinit bool     g_exited = false;
constinit lib::u64 g_exit_code = 0;

void on_panic() noexcept
{
    dev::Panic_rec r;
    r.scause  = arch::read_scause();
    r.stval   = arch::read_stval();
    r.sepc    = arch::read_sepc();
    r.sstatus = arch::read_sstatus();
    r.satp    = arch::read_satp();
    r.pid     = static_cast<lib::u32>(proc::current());
    r.tid     = static_cast<lib::u32>(tcb::current());
    //  hart 恒为 0，这不是读硬件读出来的：`mhartid` 是 M 模式的 CSR，S 模式读不到；
    // OpenSBI v1.7 的 base 扩展也没有"取 hart id"这个功能（FID 3 是 probe_extension，
    // 实测返回 1，不是 hart 号）。而本内核是单 hart 的：boot.S 在入口处对 a0（hart id）
    // 判过 "bnez a0, .Lpark"，非 0 的 hart 走停机循环。所以这里是"已被引导代码证明的常量"。
    r.hart    = 0;
    r.trap_count = arch::trap_count();
    r.trace_seq  = dev::trace::seq();
    dev::trace::panic(r);
}

void on_user_fault(arch::Trap_frame& f, lib::u64 scause, lib::u64 stval) noexcept
{
    const auto me = proc::current();

    //  结构化事件（调用点在这里是安全的：寄存器已经由 trap.S 保存）。
    //  stval 的高位会在记录里被截掉，完整值在日志行与 panic_rec 里。
    dev::trace::event(dev::Trace_id::Fault, static_cast<lib::u32>(scause),
                      static_cast<lib::u32>(stval));

    //  Linux 的映射：页错误/访问故障得到 SIGSEGV；非法指令得到 SIGILL；
    // `ebreak` 得到 SIGTRAP；未对齐得到 SIGBUS。
    lib::u32 sig = 11;                                      // SIGSEGV
    switch (scause) {
    case 2:  sig = 4;  break;                               // SIGILL
    case 3:  sig = 5;  break;                               // SIGTRAP
    case 0: case 4: case 6: sig = 7; break;                 // SIGBUS（取指/未对齐）
    default: sig = 11; break;                               // 12/13/14/15/1/5/7 则 SIGSEGV
    }

    lib::kprintf("[m0] user: pid=%u 的 U 态故障 scause=0x%x stval=0x%x sepc=0x%x"
                 " ⇒ 投 SIG%u 并终止该进程（内核继续）\n",
                 static_cast<unsigned long>(me), static_cast<unsigned long>(scause),
                 static_cast<unsigned long>(stval), static_cast<unsigned long>(f.sepc),
                 static_cast<unsigned long>(sig));

    proc::mark_signalled(me, sig);      // 父进程的 wait4 会看到"被信号杀死"
    sched::exit_current();              // 不返回
}

bool exit_happened() noexcept { return g_exited; }

lib::u64 last_exit_code() noexcept { return g_exit_code; }

void switch_to_process(tcb::Id next) noexcept
{
    // 目标执行体绑定的 pid；内核实体没有 pid，于是 `No_pid`、于是不动 `satp`。
    const auto pid = static_cast<proc::Pid>(tcb::user_data(next));
    const auto snap = proc::get(pid);
    if (!snap.has_value()) { return; }

    if (vm::user_space_root() == snap.value().as.root.raw) { return; }   // 没变就不动
    //  结构化事件：只有真的换了地址空间才记一条（切换钩子每次调度都跑，
    //  全记会在几秒内把 512 条的环形缓冲绕好几圈，把引导期的事件挤掉）。
    dev::trace::event(dev::Trace_id::Switch, static_cast<lib::u32>(pid),
                      static_cast<lib::u32>(next));
    vm::install_user_space(snap.value().as);
}

void user_entry_fn() noexcept
{
    const auto pid = proc::current();
    const auto snap = proc::get(pid);
    if (!snap.has_value()) { return; }
    vm::install_user_space(snap.value().as);
    on_user_resume();
    arch::arch_enter_user(snap.value().frame_va);   // 不返回
}

} // namespace kernel::syscall
