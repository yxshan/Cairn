# 02 · 进程与调度（`proc` / `sched` / `tcb`）v1 子系统规格调研

> **性质**：调研文档，**不具效力**（README §一 层级 4）。接口全部是**草案**，成为契约须走 S7.1 → S7.4。只引条款号，不复述标准原文。
> **依据**：标准 v2.7 的 S1.1–S1.3、C1–C6、S3.1–S3.3、S3.7.2/.3/.4、S4.1–S4.7、S5.2–S5.4、S6.1–S6.4、附录 D.1/D.3、E.5/E.6；ADR-0006（决定 2）、ADR-0007、ADR-0008。
> **同时审查**：`docs/设计参考-子系统实现.md` §3（问题见 F3/F4/F8/F9）、`research/v1-specs/05-ipc-cap.md` §2.6（`Waiter` 归属，见 F5）。**边界**：trap 入口、CSR、时钟中断的**机制**归入口子系统（t6），本文只声明需要它提供什么（§2.6）；SMP、pthread、优先级反转、cgroup 式限制、多核亲和一律范围外（§1.2）。
> **代码校验**：全部片段以 05 §2.1 的 `lib` 草案类型为桩，用 `clang++ -std=c++20 --target=riscv64-unknown-elf -march=rv64gc -mabi=lp64 -ffreestanding -fno-exceptions -fno-rtti -nostdlib -nostdinc++ -Wall -Wextra -Werror` 与 host 各过一遍 `-fsyntax-only`（写作时实测通过）。

**速览（四条）**

1. v1 是**一进程一线程**，但 `Thread` 是**独立类型**且对用户不可达：「保留但不授予」（S3.7.3）的确切含义是——`Thread` 不出现于任何 syscall 边界，其操作全是内核内部函数，句柄是内部 `Thread_id{index,gen}`（F14）。
2. 上下文切换只保存 psABI 的**被调用者保存集合**（ra/sp/s0–s11）；trap 帧与切换帧是两个不同结构，前者的存取在 `arch`（入口），"何时切、切到谁"在 `sched`，"状态存在哪"在 `tcb`（§2.6）。就绪队列的元素是**内核内部句柄**而非能力：能力是给用户的授权抽象，不是内核的调度账本；混用就会出现"枚举 tid 就能 kill"（D.1），而那正是 ADR-0006 决定 2 要消灭的。
3. `fork` 的**显式衰减参数是通用权利上限**（`GenericSet`）：`ceiling = GAll` ⇒ 逐项 `intersect(held, GAll) == held` ⇒ 与 POSIX 逐项一致；比 `GAll` 窄才是本系统比 POSIX 多的能力（§2.7）。
4. **最大的缺口不在设计，在 S5.3 的清单本身**：riscv64 上**没有 `fork` 系统调用**（musl 走 `clone`），`_Exit` 首选 `exit_group`，信号返回必须 `rt_sigreturn`，musl 的 `raise()` 用 `tkill`（F1）。

## 1. 待完成内容

### 1.1 范围内（按实现顺序；每条标服务验收项）

| # | 内容 | 验收项 | 要点 |
|---|---|---|---|
| I1 | **执行体表示 + 上下文切换 + 内核执行体**：`Thread` + `Process` 1:1，`arch::switch_to` 与切换时机，引导栈 → 第一个用户进程 | V0、V6、V8 | `Process` = `AddressSpace` + `CapSpace` + `Thread`（S3.1）；`Thread` 不进用户能力空间；保存集 = ra/sp/s0–s11（§5.3）；另有 idle 执行体兜底（无就绪者时 `wfi`） |
| I2 | **`Process` 对象类型 + `current()` + `lib::Waiter`** | V7、V10、V13 | 无裸指针、无全局访问器（F4）；`Waiter` 的类型必须在 `lib`（`dev ✗ tcb`，F5），队列与状态归 `tcb` |
| I3 | **两个状态机纯核心**：`core_transition.cpp`（线程）、`core_life.cpp`（进程） | V6、V10 | 线程 `Created/Ready/Running/Blocked/Dead`（终态吸收，E.5）；进程 `Live/Zombie/Reaped` 与状态编码（F3） |
| I4 | **策略模板 + 就绪队列 + 抢占点 + 超时队列** | V5、V6、V14 | `RoundRobin` 纯核心（可穷举）+ `Scheduler<P>` 外壳（F7）；tick 通路见 F6；`nanosleep` 的键 = 绝对 tick |
| I5 | **`fork` / `execve`**：能力空间复制与显式衰减；映像替换、`pid` 不变、能力空间保留 | V10 | `Inherit{Mode, gen_ceil, only}`，`Mode::All + GAll` = POSIX 口径；`execve` 除 `FD_CLOEXEC` 外全保留，**不得**默认做额外衰减（F8） |
| I6 | **`wait4` / `exit`**：僵尸、孤儿收养、退出码 | V10 | 状态编码 `(code & 0xFF) << 8`；僵尸在 `Reap` 前一直存在 |
| I7 | **ELF 加载 + 用户栈与初始寄存器** | V8、V10 | ET_EXEC + EM_RISCV + PT_LOAD；`p_vaddr ≡ p_offset (mod p_align)`；拒绝 `PT_INTERP`；`a0=argc`、`a1=argv` |
| I8 | **信号最小子集**：handler 表 + pending/blocked + 真投递 + 返回 | V13 | 见 §2.4、F1、F7；含 `rt_sigframe`（`mcontext_t` = `__gregs[32]` + FP） |
| I9 | **L1 测试集**：状态机穷举、ELF 解析、信号集、RR 选择 | V6、V10 | S6.1：这些决策全部不需要 QEMU |

### 1.2 范围外（点明边界与重新触发条件）

| 项 | 为什么 v1 不做 | 重新触发条件 |
|---|---|---|
| **SMP / 多核 / CPU 亲和**；**pthread / 用户态线程** | S1.3；不为将来预置 per-hart 字段（过早设计）。S3.7.3 + S5.3 无相关调用 | 引入第二个 hart；需要用户线程（届时 `Thread` 权利表走 ADR，D.1 已给形状） |
| **优先级反转 / 优先级继承 / 实时类**；**cgroup 式资源限制 / `rlimit` / CPU 配额**；**完整 POSIX 信号**（排队实时信号、`siginfo` 内容、`ptrace`） | v1 只有 RR，没有优先级就谈不上反转；配额类属 S1.3；信号只承诺三个调用，最小子集见 §2.4 | 引入优先级或阻塞锁；需要资源隔离；需要 `sh -i`、调试器或 `sigqueue` |
| **进程组 / 会话 / `setpgid` / `tcsetpgrp`** | S5.3 无；由此**交互式作业控制不可用**（F10） | 需要 `sh -i` 的 `fg`/`bg` |
| **COW `fork`**；内核任意点抢占；`clone` 的 `CLONE_VM` 等共享语义 | S1.3（性能优化范围外），正确性优先；单核 + 显式抢占点足够；静态 busybox 只需普通 fork | 内存/延迟成为瓶颈；需要低延迟；需要 `posix_spawn` 零拷贝路径 |

## 2. 对应接口（草案）

### 2.0 依赖方向、对象类型与两个结构性决定

依赖（S3.2）：`tcb` ✓ `lib` `arch` `cap` `vm`，✗ `sched`、✗ `proc`；`sched` ✓ `lib` `cap` `tcb`，✗ `arch`；`proc` ✓ 除 `syscall` 外全部。对象类型（S3.7.2/.3）：`Process`（`Signal` `Wait` `Spawn`）；`Thread`（**无权利**，持有即全权，v1 不向用户授予）。

- **决定 A（解 `tcb ✗ proc`）**：`tcb` 只暴露 **owner token**（`Owner{index,gen}`，一个**值**），`proc` 用它找回 `Process`。"从当前执行体找到它的 Process"因而不需要 `tcb` 认识 `proc` 的类型，也不需要 `void*`（F4）。
- **决定 B（解"当前进程"）**：`current()` **不在 `tcb` 上**而在 `proc` 上，返回 `Result<Cap<Process,…>, Err>`；实现是"用 owner token 找到调用者自己的能力空间，再取该空间的**固定自身槽位**"（05 §2.5）——全程是值与代数校验，无裸指针、无按名查找（C2）。

### 2.1 纯核心 1：线程状态机 `src/tcb/core_transition.cpp`

```cpp
namespace kernel::tcb {
using lib::u8;
enum class Run : u8 { Created, Ready, Running, Blocked, Dead };
enum class Ev  : u8 { Admit, Pick, Preempt, Block, Wake, Exit };
// 转移表（F13：编译期常量）。行 = Run，列 = Ev = {Admit, Pick, Preempt, Block, Wake, Exit}
constexpr Run Table[5][6] = {
    { Run::Ready,   Run::Created, Run::Created, Run::Created, Run::Created, Run::Created },
    { Run::Ready,   Run::Running, Run::Ready,   Run::Ready,   Run::Ready,   Run::Dead    },
    { Run::Running, Run::Running, Run::Ready,   Run::Blocked, Run::Running, Run::Dead    },
    { Run::Blocked, Run::Blocked, Run::Blocked, Run::Blocked, Run::Ready,   Run::Dead    },
    { Run::Dead,    Run::Dead,    Run::Dead,    Run::Dead,    Run::Dead,    Run::Dead    },
};
constexpr Run step(Run s, Ev e) noexcept {    // 状态图的唯一入口（E.5）：终态吸收
    return Table[static_cast<u8>(s)][static_cast<u8>(e)];
}
static_assert(step(Run::Ready, Ev::Pick) == Run::Running);
static_assert(step(Run::Dead, Ev::Admit) == Run::Dead);
}  // namespace kernel::tcb
```

### 2.2 纯核心 2：进程生命周期 `src/proc/core_life.cpp`

```cpp
namespace kernel::proc {
using lib::u8; using lib::i32;
// 线程状态与进程状态是两个状态机（F3）：僵尸 = 进程已死、资源未回收；Reaped 是终态
enum class Life : u8 { Live, Zombie, Reaped };
enum class LifeEv : u8 { Exit, Reap, Adopt };
constexpr Life step_life(Life s, LifeEv e) noexcept {
    return e == LifeEv::Adopt ? s
         : s == Life::Live   ? (e == LifeEv::Exit ? Life::Zombie : s)
         : s == Life::Zombie ? (e == LifeEv::Reap ? Life::Reaped : s) : s;
}
// wait4 的状态编码（Linux/musl，§5.3）：正常退出 = (code & 0xFF) << 8
constexpr i32  encode_exit(i32 c) noexcept { return (c & 0xFF) << 8; }
constexpr i32  encode_signal(u8 sig) noexcept { return static_cast<i32>(sig) & 0x7F; }
constexpr bool was_signaled(i32 st) noexcept { return ((static_cast<lib::u32>(st) & 0xFFFFu) - 1u) < 0xFFu; }
static_assert(!was_signaled(encode_exit(42)) && was_signaled(encode_signal(9)));
static_assert(step_life(Life::Live, LifeEv::Exit) == Life::Zombie);
}  // namespace kernel::proc
```

### 2.3 纯核心 3：ELF 校验 `src/proc/core_elf.cpp`

```cpp
namespace kernel::proc {
using lib::u8; using lib::u16; using lib::u32; using lib::u64; using lib::Span;
struct Ehdr { u8 ident[16]; u16 type, machine; u32 version; u64 entry, phoff, shoff;
              u32 flags; u16 ehsize, phentsize, phnum, shentsize, shnum, shstrndx; };
struct Phdr { u32 type, flags; u64 offset, vaddr, paddr, filesz, memsz, align; };
static_assert(sizeof(Ehdr) == 64u && sizeof(Phdr) == 56u);            // F13：布局即条约
constexpr u16 EtExec = 2u, EmRiscv = 243u, PtLoad = 1u;
// ELF64 / LSB / version 1（ident[7]=OSABI 不检查）+ ET_EXEC + EM_RISCV：静态可执行
constexpr bool header_ok(Ehdr const& e) noexcept {
    return e.ident[0] == 0x7Fu && e.ident[1] == 0x45u && e.ident[2] == 0x4Cu && e.ident[3] == 0x46u
        && e.ident[4] == 2u && e.ident[5] == 1u && e.ident[6] == 1u && e.type == EtExec
        && e.machine == EmRiscv && e.ehsize == 64u && e.phentsize == 56u && e.phnum != 0u;
}
// gABI 的 Program Loading：p_filesz ≤ p_memsz、p_align 是 2 的幂或 0/1、
// p_vaddr ≡ p_offset (mod p_align)。段须按 p_vaddr 升序，e_entry 须落在某个 PT_LOAD 内，
// 出现 PT_INTERP 即拒绝（v1 无动态链接，S1.3）
constexpr bool phdr_ok(Phdr const& p) noexcept {
    return p.filesz <= p.memsz && (p.align & (p.align - 1u)) == 0u
        && (p.align < 4096u || ((p.vaddr - p.offset) % p.align) == 0u);
}
constexpr bool is_load(Phdr const& p) noexcept { return p.type == PtLoad && p.memsz != 0u; }
static_assert(is_load(Phdr{ PtLoad, 0u, 0u, 0x10000u, 0u, 0u, 0x10u, 0x1000u }));  // L1 可穷举
static_assert(!header_ok(Ehdr{}));                                    // 全零头必须被拒
static_assert(!phdr_ok(Phdr{ PtLoad, 0u, 0u, 0x10000u, 0u, 0x30u, 0x20u, 0x1000u }));
}  // namespace kernel::proc
```

### 2.4 纯核心 4：信号集与投递判定 `src/proc/core_signal.cpp`

```cpp
namespace kernel::proc {
using lib::u8; using lib::u32; using lib::u64;
enum class Sig : u8 {                       // 编号与 Linux 一致；v1 只用到其中一小部分
    None = 0, Hup, Int, Quit, Ill, Abrt = 6, Fpe = 8, Kill, Usr1, Segv, Usr2, Pipe, Alrm,
    Term, Chld = 17, Cont, Stop, Tstp, Ttin, Ttou, Urg, Xcpu, Xfsz, Vtalrm, Prof, Winch };
struct Sigset { u64 bits; };                                          // 64 位下 sigset_t = 8 字节
constexpr Sigset bit(Sig s) noexcept { return Sigset{ 1ull << static_cast<u32>(s) }; }
constexpr Sigset add(Sigset a, Sigset b) noexcept { return Sigset{ a.bits | b.bits }; }
constexpr bool   has(Sigset a, Sig s) noexcept { return (a.bits & bit(s).bits) != 0ull; }
constexpr Sigset unblockable() noexcept { return add(bit(Sig::Kill), bit(Sig::Stop)); }
enum class How : u8 { Block = 0, Unblock = 1, Setmask = 2 };
constexpr Sigset apply(How how, Sigset cur, Sigset arg) noexcept {
    const Sigset s = how == How::Block   ? add(cur, arg)
                   : how == How::Unblock ? Sigset{ cur.bits & ~arg.bits } : arg;
    return Sigset{ s.bits & ~unblockable().bits };      // **SIGKILL/SIGSTOP 静默剔除**（§5.3）
}
constexpr Sig next_deliverable(Sigset pending, Sigset blocked) noexcept {   // 最小号优先
    const u64 live = pending.bits & ~blocked.bits;
    for (u32 i = 0u; i < 64u; ++i) if (((live >> i) & 1ull) != 0ull) return static_cast<Sig>(i);
    return Sig::None;
}
static_assert(!has(apply(How::Block, Sigset{ 0ull }, bit(Sig::Kill)), Sig::Kill));
static_assert(next_deliverable(bit(Sig::Int), Sigset{ 0ull }) == Sig::Int);
}  // namespace kernel::proc
```

**"承诺范围内"的下限**（判据：静态链接的 busybox 能用）：handler 表（每信号 handler/mask/flags）、`pending`/`blocked` 两个 64 位集、返回用户态前的**真投递**（构造 `rt_sigframe` → `sepc`=handler、`ra`=返回蹦床）、`rt_sigreturn` 恢复现场、`kill` 能把 `SIGTERM` 变成默认终止（`WIFSIGNALED` 路径）。**不做**：信号排队、`siginfo` 内容（除 `si_signo`）、`SIGSTOP/SIGCONT` 的作业控制。

### 2.5 纯核心 5：调度策略 `src/sched/core_rr.cpp`

```cpp
namespace kernel::sched {
using lib::u32;
struct RoundRobin {
    u32 cursor, quantum, used;                                        // 上次选中 / 片长 / 已用
    constexpr u32 choose(u32 n) const noexcept { return n == 0u ? 0u : (cursor + 1u) % n; }
    constexpr bool expired() const noexcept { return used >= quantum; }
    constexpr RoundRobin after_tick() const noexcept { return RoundRobin{ cursor, quantum, used + 1u }; }
    constexpr RoundRobin after_pick(u32 n) const noexcept { return RoundRobin{ choose(n), quantum, 0u }; }
};
static_assert(RoundRobin{ 0u, 4u, 0u }.choose(2u) == 1u);
static_assert(RoundRobin{ 0u, 4u, 0u }.choose(0u) == 0u);             // 空队列不越界
static_assert(RoundRobin{ 0u, 4u, 4u }.expired() && !RoundRobin{ 0u, 4u, 3u }.expired());
// F7：策略用模板注入。约束用 requires-expression（-nostdinc++ 下不引入 <concepts>）
template <class P>
concept SchedPolicy = requires(P const& p, u32 n) {
    p.choose(n); p.expired(); p.after_tick(); p.after_pick(n);
};
static_assert(SchedPolicy<RoundRobin>);
}  // namespace kernel::sched
```

### 2.6 从入口子系统（t6）需要的机制接口（与 `06-entry.md` 对齐）

```cpp
// include/kernel/arch/riscv64/context.h —— **由入口子系统提供**，本文只声明需求
namespace kernel::arch {
struct TrapFrame { lib::u64 x[32], sepc, sstatus; };  // 值快照；**FS ≠ Off**，否则 U 态浮点非法
struct Context   { lib::u64 ra, sp, s0, s1, s2, s3, s4, s5, s6, s7, s8, s9, s10, s11; };
static_assert(sizeof(TrapFrame) == (32u + 2u) * 8u && sizeof(Context) == 14u * 8u);
void      switch_to(Context& from, Context const& to) noexcept;   // 只动这 14 个 + CSR_STATUS
TrapFrame take_trap_frame() noexcept;                            // 值：tcb 拷进 Thread
void      load_trap_frame(TrapFrame const& tf) noexcept;
void      set_timer(lib::u64 absolute_ticks) noexcept;           // sbi_set_timer；t6 草案名 set_deadline
lib::u64  now_ticks() noexcept;                                  // rdtime
void      set_tick_hook(void (*hook)(lib::u64 now, lib::u64 interval)) noexcept;  // 见 F6
}  // namespace kernel::arch
```

**三方分工**：trap 帧的存取与切换的机器码在 `arch`（入口）；"何时切、切到谁"在 `sched`；"被切换执行体的状态与 trap 帧存在哪"在 `tcb`——与 S3.1 把 `arch` 列为"上下文切换"的机制提供者一致，故 04-dev.md 的"上下文切换归入口子系统"应读作**只含机器码部分**。`06-entry.md` 已给出 `Trap_action::Reschedule` 与 `now_ticks`/`set_deadline`，与本节的请求同构，**命名以其草案为准**。

### 2.7 三个模块的副作用外壳

```cpp
namespace kernel::tcb {                 // 外壳：只做效果（F1）
using lib::Err; using lib::Result; using lib::u32;
struct Thread_id { u32 index, gen; };   // 内核内部句柄（含代数）；**不是能力**（F14）
struct Owner     { u32 index, gen; };   // 指向 proc 的 Process；tcb 不认识 proc 的类型（决定 A）
Result<Thread_id, Err> create(Owner o) noexcept;
Result<void, Err>      start(Thread_id t, arch::TrapFrame const& tf) noexcept;  // 首次进用户态
Result<void, Err>      block(lib::Waiter& w) noexcept;      // 只登记 + 改 Run::Blocked
Result<void, Err>      unblock(lib::Waiter& w) noexcept;    // 唤醒一个等待者（不改队列）
[[nodiscard]] Owner current_owner() noexcept;               // 值；proc::current() 靠它（决定 B）
[[nodiscard]] Run   current_run() noexcept;
void                exit_current() noexcept;                // 线程侧；进程侧僵尸由 proc 处理
}  // namespace kernel::tcb
namespace kernel::sched {
using lib::Err; using lib::Result; using lib::u64;
template <SchedPolicy P>
class Scheduler {
public:
    constexpr explicit Scheduler(P p) noexcept : policy_(p) {}
    Result<void, Err>           admit(tcb::Thread_id t) noexcept;   // → Ready
    Result<tcb::Thread_id, Err> pick() noexcept;                    // 选下一个 Running
    void                        retire(tcb::Thread_id t) noexcept;  // → Dead
    [[nodiscard]] bool          on_tick(u64 now) noexcept;          // 返回是否需抢占
private:
    P policy_;                      // 就绪/超时队列：sched 的单一命名所有者（F4）
};
using Default = Scheduler<RoundRobin>;
}  // namespace kernel::sched
namespace kernel::proc {
using lib::Err; using lib::Result; using lib::u8; using lib::i32;
using lib::GenericSet; using lib::SlotRef; using lib::Span;
enum class ProcessRight : u8 { Signal = 0, Wait = 1, Spawn = 2 };
constexpr lib::RightsSet<ProcessRight> ProcAll{ 0x7u };   // 三权利全集；衰减只经 intersect（C3）
class Process { public: using Spec = lib::RightsSet<ProcessRight>; struct CapFactory; };
// fork 的递入口径：**通用权利**是唯一被衰减的东西（专属权利不变 ⇒ 与 POSIX 可比）
struct Inherit { enum class Mode : u8 { All, Listed };
                 Mode mode; GenericSet gen_ceil; Span<SlotRef const> only; };
constexpr Inherit posix_inherit() noexcept { return { Inherit::Mode::All, lib::GAll, {} }; }
static_assert(posix_inherit().gen_ceil == lib::GAll);      // ceiling = All ⇒ 逐项不衰减
Result<cap::Handle<Process>, Err> fork(cap::CapSpace& cs,  // 需父 Process::Spawn（S3.7.4）
        cap::Cap<Process, lib::GAll, ProcAll> const& parent, Inherit inh) noexcept;
Result<void, Err> execve(cap::Handle<Process>& self, cap::CapSpace& cs,  // 需 File::Execute
        cap::Cap<fs::File, lib::GAll, fs::FileAll> const& image, Span<u8 const> argv_env) noexcept;
Result<i32, Err> wait4(cap::CapSpace& cs, i32 pid, bool nohang) noexcept;  // 需 Process::Wait
[[noreturn]] void exit_current(i32 code) noexcept;
Result<void, Err> signal(cap::Cap<Process, lib::GAll, ProcAll> const& t, Sig s) noexcept;
Result<cap::Cap<Process, lib::GAll, ProcAll>, Err> current() noexcept;     // F4：回能力不返指针
}  // namespace kernel::proc
```

**`gen == All` ⇒ 与 POSIX 完全一致（四步）**

1. POSIX 的 `fork` 是"子进程获得父进程 fd 表的**逐项独立拷贝**（除置了 `FD_CLOFORK` 的项）"（§5.3）。本项目里 fd 就是能力空间槽位索引（C5 / S5.4），故"拷贝 fd 表" = "把父空间每个可继承槽位安装进子空间"。
2. 安装时唯一的衰减算子是 `intersect`（S3.7.4 的静默降级）。令 `gen_ceil = GAll = {Duplicate, Transfer}`：`intersect(held, GAll) == held` **对每个槽位成立** ⇒ 逐项权利相等 ⇒ 与 POSIX 一致。
3. 反过来，`gen_ceil ⊊ GAll` 是 POSIX 没有的旋钮：去掉 `Duplicate` ⇒ 子进程能读写但 `dup` 失败；去掉 `Transfer` ⇒ 子进程不能把能力传出去。**这是本系统比 POSIX 多的能力**，且只能更窄。
4. **默认值必须由 `syscall` 层传入**（`posix_inherit()`），`proc` 内不得硬编码任何其它默认（默认若漏掉 `Duplicate`，`sh` 的 `dup2` 在 V14 直接失败）。

### 2.8 逐 syscall 落点（含 S5.3 缺口的编号）

| syscall | 号 | 落点 | 所需权利 | 备注 |
|---|---|---|---|---|
| `clone` | 220 | `proc::fork` | 父 `Process::Spawn` | **S5.3 写的 `fork` 在 riscv64 上无编号**（F1）。只接受 musl 用的 `clone(SIGCHLD,0)`，其余 flag → `EINVAL` |
| `execve` | 221 | `proc::execve` | `File::Execute` + 自身 `Process` | pid 不变、`FD_CLOEXEC` 之外全保留（F8） |
| `wait4` | 260 | `proc::wait4` | 目标 `Process::Wait` | `pid` 解析见 F2；`WNOHANG` 支持，`WUNTRACED` 未定 |
| `exit` / `exit_group` | 93 / 94 | `proc::exit_current` | — | musl 的 `_Exit` **首选 94**（F1） |
| `getpid`/`getppid` | 172/173 | `proc` | — | pid 语义见 F12 |
| `kill` / `tkill` | 129 / 130 | `proc::signal` | 目标 `Process::Signal` | musl 的 `raise()` 用 **130**（F1） |
| `rt_sigaction` / `rt_sigprocmask` | 134 / 135 | `proc` | — | `sigsetsize != 8` → `EINVAL`（§5.3）；`SIGKILL`/`SIGSTOP` 静默剔除 |
| `rt_sigreturn` | 139 | `proc` + 入口 | — | **S5.3 无此调用，但信号返回必需**（F1/F7） |
| `set_tid_address` / `nanosleep` / `clock_gettime` / `sched_yield` / `sigaltstack` | 96 / 101 / 113 / 124 / 132 | `proc` / `sched` / 入口 | — | musl 的 `_Fork` 在**子进程里立刻**调 96（F1）；101 的键 = 绝对 tick，`now` 由入口给（F6）；113 与 V5 的 tick 同源；**124/132 未定**：busybox 是否在 V14 路径上用未核实 |

## 3. 完备性论证

### 3.1 对照 S5.3（本子系统的每一个承诺调用）

| S5.3 项 | 状态 | 依据 / 缺口 |
|---|---|---|
| `fork` | **不成立** | riscv64 的 asm-generic 表里**没有 `fork`**；musl 的 `_Fork` 走 `clone(SIGCHLD, 0)`。必须实现 `clone`(220) 且只支持该 flag 组合 → **须 ADR**（F1）。I5 的 `Inherit` 提供 `Mode::All + GAll` = POSIX 口径 |
| `execve` / `wait4` / `exit` / `getpid` / `getppid` | 成立 | 纯核心校验 + `vm` 映射 + 能力空间保留（I6）；`core_life` 的僵尸与回收 + 状态编码；musl 的 `_Exit` 先试 `exit_group`(94) 再落回 `exit`(93)，两个都要实现（F1）；pid 的分配与孤儿收养语义前置见 F2/F12 |
| `rt_sigaction` / `rt_sigprocmask` / `clock_gettime` / `nanosleep` | 成立（信号**须真投递**） | `core_signal` + `rt_sigframe`；`sigsetsize` 校验（§5.3）；时间归入口 / `sched` 的超时队列 |
| `kill` | 成立（**语义受限**） | 需目标 `Process::Signal`；非子进程 → `ESRCH`，与 Linux 不同（F2） |
| （S5.3 之外但必需）`clone`、`exit_group`、`rt_sigreturn`、`tkill`、`set_tid_address` | **缺口** | 全部是静态 busybox 的必经之路（F1） |

### 3.2 对照 V0–V14

- **主责**：V6（状态机、切换、RR；L2 = 两个执行体交替输出）、V8（`TrapFrame` 初值、用户栈布局、`sp`/`a0` 约定）、V10（`fork`/`execve`/`wait4`/`exit` + ELF 加载）。
- **必需**：V0（内核执行体与首个用户进程）、V5（tick 通路与抢占判定）、V7（`lib::Waiter` 的阻塞/唤醒，被 `ipc` 消费）、V13（信号最小子集）、V14（`nanosleep`/`getpid`/`wait4` 的 busybox 路径，**F1 决定成败**）；**消费** V3/V3b（`Process` 三权利挂上）与 V4（每进程一 `AddressSpace`）；**无贡献** V1、V2、V9、V11、V12。

## 4. 可扩展性分析

**该留的扩展点（留点，但不实现）**

1. **`Thread` 与 `Process` 分离**：加线程时 `Process` 内变成 1..N 个 `Thread`，`Process` 的权利表**不动**；新出现的 `Thread` 操作须走 ADR，D.1 已给出形状（`Cap<Thread,Signal>` 与 `Cap<Thread,SetSched>` 是两种不同权力）——这正是现在不把两者合并的理由（ADR-0006 决定 2）。
2. **策略模板 + `SchedPolicy` 约束**：换 EEVDF / 多级反馈队列只需新增一个满足约束的纯类型；`sched` 仍不依赖 `arch`，新策略可在 L1 穷举。
3. **两个状态机各自独立**：加 `Stopped`（作业控制）只改 `core_transition`/`core_life` 的表与断言，不触碰切换与队列。
4. **`lib::Waiter` + 有界等待队列 + 绝对 tick 的超时队列**：将来 `dev` 需要阻塞 I/O 时唤醒动作经 `lib` 的等待者抽象回传（`dev` 仍不必 include `sched`/`tcb`，S3.2 注）；加"带超时的阻塞"（futex 雏形、`poll` 超时）不需改接口，只多一个入队调用。
5. **`Inherit` 的三元组**：`Mode::Listed` 已给"显式交出少量能力"（D.1 的 `cap_enter` 方向）留位，v1 只用 `All`——**字段现在就留**，否则将来加要触发 S7.5 冻结后的 ADR + 全量回归。

**过早设计（明确不做）**：优先级 / 实时类 / CPU 配额字段（无验收项支撑，R4 的精神）；per-hart 字段与亲和掩码（单核下是纯负担）；完整 `siginfo` / 实时信号排队（S5.3 未承诺，且会强加一条中断内分配路径，S4.3 禁止）；COW 与页引用计数（等 `Frame` 引用计数因 `mmap` 共享而必须存在时再顺带做）。

## 5. 与标准的符合性 + 发现的问题

### 5.1 逐条符合性

| 条款 | 落地方式 | 判定 |
|---|---|---|
| C1 无环境权威 / C2 三途径 | `kill`/`wait4` 只认**持有的 `Cap<Process>`**，不认 pid 身份，`proc` 内无 uid/名字判断；途径 1 = `fork`（子空间 ⊆ 父空间），无"按名查找进程"接口 | 符合（`kill(pid)` 的解析见 F2） |
| C3 / C4 / C5 / C6 / S3.1–S3.3 | 只有 `intersect`，`fork` 的 `gen_ceil` 与"子空间 ⊆ 父空间"双重约束；接口不出现裸指针（`Thread_id`/`Owner`/`SlotRef` 都是**值**，`current()` 返回能力）；pid 是能力的别名而非独立真相；队列用 S4.6 的锁协议且睡眠不持自旋锁；状态在 `tcb`、策略在 `sched`、生命周期与 ELF 在 `proc`，`tcb ✗ sched`、`tcb ✗ proc`（决定 A 解）、`sched ✗ arch`（F5/F6 解） | 符合（设计参考的 `current()` 提议见 F4） |
| S3.7.3 / S3.7.4 / S4.5 / S4.7 | `Thread` 不出现在任何 syscall 边界（接口含义见 F14）；`Spawn` ⇒ 子空间 ⊆ 父空间，由 `cap::derive` 的 `intersect` 落地；`Result<T,Err>`；五个 `core_*` 纯核心且每个纯函数至少一条 `static_assert`（S4.7 的 F1/F2/F4/F5/F7/F10 各条，实测中抓出本文一处位域笔误）；`Scheduler<P>` 而非虚函数；队列是单一命名所有者；无裸指针跨模块 | 符合 |
| S5.3 | 见 §3.1：**清单本身有缺口** | **部分不符，须 ADR** |

### 5.2 发现的问题（待队长 / 标准侧裁决）

| # | 严重度 | 问题 | 建议 |
|---|---|---|---|
| **F1** | **blocker** | **S5.3 的清单在 riscv64 Linux ABI 上跑不起来**：① riscv64 的 asm-generic 表**没有 `fork`**（无 `__NR_fork`），musl 的 `fork()` → `_Fork()` → `clone(SIGCHLD, 0)`；② musl 的 `_Exit` **先调 `exit_group`(94)**；③ 信号处理函数返回必须走 `rt_sigreturn`(139)，S5.3 不含它；④ musl 的 `raise()` 用 **`tkill`(130)**；⑤ musl 的 `_Fork` 在子进程里立刻调 `set_tid_address`(96)。只实现 S5.3 的编号，静态 busybox 的 fork/exec/信号三条路径全断 | 走 S7.1 → S7.4，向 S5.3 补 5 项：`clone`、`exit_group`、`rt_sigreturn`、`tkill`、`set_tid_address`。**这是本调研最重要的一条**：它不是设计问题，是清单与目标 ABI 的对账 |
| **F2 / F12** | high / low | **S1.1 的"Linux 语义"与 C2 的"不存在按名查找"在 `kill`/`wait4` 上真实冲突**：`pid` 是整数名字，能力模型里没有"pid → 对象"的授权路径 | 由 ADR 定口径：`pid` 只在**调用者已持有的 `Cap<Process>`** 中解析 ⇒ `kill(非子进程)` = `ESRCH`、`kill(-1,sig)` = 对全部持有 `Signal` 的进程广播、`kill(pid,0)` = 持有性探测。S5.3 的"语义受限"一段目前只列了 `chmod/chown/setuid` 类，应补 `kill`/`wait4`。**F12（low，同源）**：pid 分配与回绕、`getppid` 在父进程已退出时的取值、孤儿收养的落点均**未定**——倾向父退出即由 `init` 收养（`LifeEv::Adopt`）、`getppid` 返回 1，pid 复用靠 `Process_id` 的代数兜底 |
| **F3** | high | 设计参考 §3.1 把线程状态与进程状态合成**一个** `TaskState{Created,Ready,Running,Blocked,Dead}`，**没有僵尸** → V10 要的"僵尸、孤儿、退出码传递"无法表达 | 拆成两个纯核心状态机：`tcb::Run`（§2.1）与 `proc::Life`（§2.2）。僵尸是**进程**状态，`Dead` 是**线程**状态 |
| **F4** | high | 设计参考 §3.3 建议 `current()` 返回 `Borrowed<Cap<Process>>`，但仍暗示一个全局访问器；而"当前进程"在 `tcb` 与 `proc` 之间没有合法通路（`tcb ✗ proc`） | 按 §2.0 的决定 A/B：`tcb` 只给 `Owner`（值），`proc::current()` 返回能力。接口里出现 `Thread*`/`Process*` 即违规（S3.3） |
| **F5 / F6** | medium | **`Waiter` 的类型必须在 `lib`，不能在 `tcb`**：S3.2 里 `dev ✗ tcb`，且 S3.2 的注明说"用 `lib` 层定义的等待者抽象把唤醒动作回传"；05 §2.6 写的 `tcb::Waiter` 与之冲突。**同时**：时钟 tick 的唯一合法通路不明确（`arch ✗ sched`，`dev` 的先例是"注册 hook"），而它是 V5 与 V6 的接缝 | 改口径为 `lib::Waiter`（POD：intrusive link + 代数），队列与状态仍归 `tcb`，否则将来 `dev` 阻塞 I/O 就必须改依赖矩阵。入口子系统在 trap 入口留 `arch::set_tick_hook(hook)`（§2.6）；`syscall` 是唯一同时 ✓ `arch` 与 ✓ `sched` 的模块，由它安装 `sched::on_tick`（承担 `policy_.after_tick()`、超时队列出队、抢占判定） |
| **F7** | medium | **信号返回地址的来源**：RISC-V Linux 由**内核**把 `ra` 置为 **vDSO 的 `rt_sigreturn`**；本项目没有 vDSO/auxv → 信号无法返回。这是 v1 的硬前置，不是优化 | 采用 **Linux 自己的 NOMMU 路径**：把 `li a7, 139; ecall` 两条指令写到用户栈上、`ra` 指向它（Linux `entry.S` 的 `__user_rt_sigreturn`）。需 `proc` × `vm` 明确"用户栈可执行"，或改映射一页只执行蹦床。**须在写 `core_signal` 前定** |
| **F8 / F9** | medium | 设计参考 §3.2 的 `exec(p, image, inherited)` 把"显式交接能力"当作 `execve` 的语义；**若其默认值 ≠ POSIX**，`sh` 会在 exec 后失去 fd。**又**：`fork` 的衰减参数只有"通用权利上限"，没有"哪些能力进子空间"（同一节的 `spawn(parent, as, gen)`），而 D.1 要求"子进程只拿到父进程交出的能力" | `execve` 默认口径必须是"`pid` 不变 + 除 `FD_CLOEXEC` 外全部槽位保留"，"显式衰减"只作**可选参数**（与 `fork` 的 `Inherit` 对称）；用本文的 `Inherit{Mode, gen_ceil, only}` 补上 `Mode::Listed`，v1 只用 `All` 但字段现在就留 |
| **F10 / F11** | low | **交互式作业控制不在范围**：S5.3 无 `setpgid`/`setsid`/`tcsetpgrp`，也无 `SIGSTOP`/`SIGCONT` 语义 ⇒ `sh -i` 不可用。**`ET_DYN` 风险**：若交付的 busybox 是 static-PIE，`header_ok` 会拒绝，而 S1.2 只写了"静态链接" | V14 的"以内建命令为准"必须显式限定为**非交互**并写进验收记录；交付脚本固定 `-static -no-pie`（或把 `ET_DYN` 支持列为独立工作项） |
| **F13 / F14** | low | 内核用 `-march=rv64gc`（S4.1）编译，编译器**可以**用浮点寄存器；而 `sstatus.FS == 0 (Off)` 时 U 态浮点指令触发非法指令异常。**F14**：就绪队列/`Thread` 表用 `Thread_id{index,gen}`（内核句柄），若它从任何 syscall 边界漏出去，"枚举 tid 就能 kill"就回归 | 入口子系统初始化时把 `sstatus.FS` 置为非 Off（建议 Dirty）并决定 FP 是否随 trap/切换保存（属入口，但直接影响 `TrapFrame` 与切换代价）。记为**接口禁令**：`Thread_id` 只允许出现在 `tcb`/`sched` 的接口上，`syscall` 层不得把它翻译成用户可见值（`getpid` 返回的是 `Process` 的 pid） |

**排期建议**：先裁决 **F1**（决定 `syscall` 的权利需求表与 V14 是否可能通过，须走 ADR 改 S5.3），再裁决 **F2/F12 与 F8/F9**（POSIX 语义边界，越晚改越贵：S7.5 冻结后要 ADR + 全量回归）；**F5/F6、F7、F13/F14** 属跨子系统，需与入口子系统（t6）同一轮对齐（F7 是写 `core_signal` 的前置）；**F3、F4、F8/F9** 是文档级修正，裁定后由 captain 统一回写。

### 5.3 一手来源

| 事实 | 来源（一手） |
|---|---|
| 整数寄存器约定与被调用者保存集合（`ra` 不保存、`sp` 保存、`s0–s1`/`s2–s11` 保存）；`EM_RISCV`=243 | RISC-V psABI：`riscv-elf-psabi-doc` 的 `riscv-cc.adoc`、`riscv-elf.adoc`（经 GitHub API 取原文） |
| `sstatus.SPP`/`SPIE`/`SIE` 语义与 `SRET` 行为；`FS` 字段存在于 `sstatus`；`FS == 0 (Off)` 时浮点指令触发 illegal-instruction | riscv-isa-manual `src/priv/supervisor.adoc`（`norm:sstatus_spp`、`norm:sstatus_spie`、`sstatus` 波形图）与 `src/priv/machine.adoc`（`norm:vsstatus_fs_op`） |
| SBI TIME：`sbi_set_timer(uint64_t stime_value)` 取**绝对时间**，EID `0x54494D45` / FID 0 | riscv-sbi-doc `src/ext-time.adoc` |
| `ET_EXEC`=2、`ET_DYN`=3、`PT_LOAD`=1；`Elf64_Phdr` 字段序与 56 字节布局；`PT_LOAD` 按 `p_vaddr` 升序；`p_vaddr ≡ p_offset (mod p_align)`；`p_filesz ≤ p_memsz`，多出的内存字节为 0 | ELF gABI（`refspecs.linuxfoundation.org/elf/gabi4+/`）ch4「ELF Header」、ch5「Program Header」 |
| 切换帧实际保存集（ra/sp/s0–s11 + `CSR_STATUS`，并 `move tp`）；返回蹦床 `__user_rt_sigreturn` = `li a7, __NR_rt_sigreturn; ecall`（NOMMU 路径写用户栈） | Linux `arch/riscv/kernel/entry.S`（`__switch_to`、`__user_rt_sigreturn`） |
| 信号返回地址由内核置为 vDSO 的 `rt_sigreturn`；`rt_sigprocmask` 的 `sigsetsize != sizeof(sigset_t)` → `EINVAL` 且 `SIGKILL`/`SIGSTOP` 被剔除；系统调用号取自 `regs->a7` | Linux `arch/riscv/kernel/signal.c`（`regs->ra = VDSO_SYMBOL(…, rt_sigreturn)`）、`kernel/signal.c`、`arch/riscv/include/asm/syscall.h`（`syscall_get_nr`） |
| **riscv64 无 `fork`**；`exit`=93、`exit_group`=94、`set_tid_address`=96、`nanosleep`=101、`clock_gettime`=113、`sched_yield`=124、`kill`=129、`tkill`=130、`tgkill`=131、`sigaltstack`=132、`rt_sigaction`=134、`rt_sigprocmask`=135、`rt_sigreturn`=139、`getpid`=172、`getppid`=173、`clone`=220、`execve`=221、`wait4`=260 | Linux `include/uapi/asm-generic/unistd.h`（全文无 `fork`）；`arch/riscv/include/uapi/asm/unistd.h` 只按位宽转 include |
| musl 的 `fork()` → `_Fork()`：`#ifdef SYS_fork … #else __syscall(SYS_clone, SIGCHLD, 0)`；子进程路径立刻 `set_tid_address`。`exit()` → `_Exit()`：先 `exit_group`，再兜底 `exit`。`raise()` 用 `tkill`；`waitpid()` 用 `wait4`。状态位编码 `WEXITSTATUS`/`WTERMSIG`/`WIFSIGNALED`；错误返回约定 `r > -4096UL` 即 errno | musl `src/process/fork.c`、`src/process/_Fork.c`、`src/exit/exit.c`、`src/exit/_Exit.c`、`src/signal/raise.c`、`src/process/waitpid.c`、`include/sys/wait.h`、`src/internal/syscall_ret.c` |
| riscv64 的 `mcontext_t` = `__gregs[32]` + FP 状态联合（`rt_sigframe` 的 `ucontext` 形状）；libc 的 `__restore_rt` 就是 `li a7, 139; ecall` | musl `arch/riscv64/bits/signal.h`、`src/signal/riscv64/restore.s` |
| `FD_CLOEXEC` = 1 存在；`asm-generic/fcntl.h` 中**没有 `FD_CLOFORK`** | Linux `include/uapi/asm-generic/fcntl.h` |
| `fork` 的子进程获得父进程 fd 的独立拷贝（除置 `FD_CLOFORK` 者）；`wait` 获取并**消费**子进程状态信息、无状态可用时阻塞；`exec` 替换进程映像、成功后不返回；`kill` 与僵尸进程、`ESRCH` | POSIX.1-2024：`functions/fork.html`、`wait.html`、`execve`、`kill.html`（pubs.opengroup.org/onlinepubs/9799919799） |
| seL4：**TCB 没有访问权利**（"access rights are associated with capabilities for Endpoints, Notifications, Pages and Replying"）；新线程初始 inactive、配置后由 `Resume` 激活；**最后一份 TCB 能力被删除时线程自动挂起**；调度 = 抢占式、256 优先级、取可运行的最高优先级线程 | `research/evidence/sel4/seL4-manual.txt` §3.1.4、§6.1.2、§6.1.3、§6.1.6 |
| 权利位 `DUPLICATE=1<<0`、`TRANSFER=1<<1`（通用层最低两位）；`task port` 是 Mach 中"对该 task 请求操作"的端口（持有 send right 即全权）——对照本文为何不把 `Process` 做成单一全权口子；Capsicum 的进程描述符也按操作拆权利（`CAP_PDGETPID`/`CAP_PDWAIT`（注明"imported unused，将来才实现"）/`CAP_PDKILL`），权利"可减不可增" | `research/evidence/zircon/rights-bits-0.3.3.rs`、`evidence/mach/kernel_principles.txt`、`evidence/capsicum/capsicum_h_15.1.txt`、`rights4.html` |
| 本机无 riscv64-**Linux** 工具链与 `busybox`；有 `qemu-system-riscv64`、`riscv64-elf-gcc`、Homebrew clang 22.1.6（riscv64 目标可用） | 本机实测（本调研当场执行 `command -v` 与 `clang++ -fsyntax-only`） |

**未取得一手来源（如实记录，结论不依赖它们）**

1. **F1 的端到端实测**：本机没有任何 riscv64 **Linux** 工具链与静态 busybox，故"只实现 S5.3 的清单跑不起来"是**由 musl 源码 + 内核 ABI 表推出**的，未做端到端复现；收紧前应在能构建 riscv64-musl binary 的环境里实测一次。
2. **`sstatus.FS` 的 Off/Initial/Clean/Dirty 四值编码**：只取到"`FS == 0 (Off)` 时浮点指令触发非法指令"与 `FS` 字段的存在性，**四值语义的逐字引文未取得**（相关段落未能定位，GitHub API 在本次调研末尾限额用尽）。**3. musl 是否在 V14 路径上用 `sigaltstack`(132)**：未核实（§2.8 标为「未定」）。
