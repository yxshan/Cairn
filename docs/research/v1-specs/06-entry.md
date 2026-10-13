# 06 入口（boot + trap + syscall）v1 规格调研

> **性质**：调研文档（**不具效力**，标准 S0.1 第 4 级）。接口一律是**草案**，成为契约须走 S7.1 → S7.4。
> **范围**：从 OpenSBI 交接到内核 → trap 机制 → 用户态切换 → syscall 三段式 → 引导时初始能力分配。**边界**：M 模式（已由 OpenSBI 接管）、二次引导装载器、SMP 启动不在范围内（S1.3），仅在 §1.2 点明。
> **与 `dev` 的边界**：本文只定义 trap 的**机制**（入口、帧、分类、返回）；具体驱动如何响应中断属 `dev`（设计参考 §5.2）。
> **不复述标准原文**，只引条款号。引用格式：`文件:行/节`。

## 0. 一手来源

| 来源 | 取用位置（2026-10-12 实测抓取） |
|---|---|
| RISC-V 特权规范（`github.com/riscv/riscv-isa-manual`，ref `main`） | `src/priv/supervisor.adoc`：§stvec(:317)、§sstatus(:95–125)、§sscratch(:531)、§sepc(:544)、§scause(:575,600)、§satp(:965,1065,1122)、§sfence.vma(:1181)；`src/priv/machine.adoc`：特权栈(:391)、ecall(:2607)、sret(:2642) |
| SBI 规范（`github.com/riscv-non-isa/riscv-sbi-doc`，ref `master`） | `ext-base.adoc`(EID `0x10`)、`ext-time.adoc`(EID `0x54494D45`)、`binary-encoding.adoc:9–12` |
| OpenSBI v1.5（`github.com/riscv-software-src/opensbi`，tag `v1.5`） | `docs/firmware/fw.md:10–16`、`firmware/fw_base.S:40–120,186–198`、`firmware/fw_jump.S:37–55`、`firmware/fw_dynamic.S:77–87`、`lib/sbi/sbi_hart.c:63,191–228,1019–1082`、`lib/sbi/sbi_hsm.c:162,165,270` |
| QEMU（`github.com/qemu/qemu`，ref `master`） | `hw/riscv/virt.c:88–109,619–700`、`hw/riscv/boot.c:94–101,153–193`、`include/hw/intc/riscv_aclint.h:79`、`docs/system/riscv/virt.rst` |
| Linux（`github.com/torvalds/linux`，ref `master`） | `arch/riscv/kernel/traps.c:327–335`、`include/uapi/asm-generic/unistd.h` |
| RISC-V psABI（`github.com/riscv-non-isa/riscv-elf-psabi-doc`，ref `master`） | `riscv-elf.adoc` §Code Models(:7–130)、`riscv-cc.adoc:23,179` |
| seL4 手册（本仓 `docs/research/evidence/sel4/seL4-manual.txt`） | 「权利按对象类型解释」(:822–828, Table 3.1)、初始线程 16 个固定槽位(:2356–2384, Table 9.1) |

**未找到一手来源**：`riscv_flush_icache` 在 riscv64 上的编号（`arch/riscv/include/uapi/asm/unistd.h` 只 `#include <asm/unistd_64.h>`，生成表未取到）→ 标「未定」，见 §3 尾。

---

## 1. 待完成内容

### 1.1 范围内

| # | 内容 | 产出 | 验收项 |
|---|---|---|---|
| E-1 | 入口点 `_start`：接 `a0=hartid`、`a1=dtb`（OpenSBI 契约），**第一件事重设 `stvec`** | `src/arch/riscv64/entry.S` | V0 |
| E-2 | BSS 清零（汇编寄存器循环，不调用函数）、设首个内核栈 `sp` | 同上 + `linker.ld` 符号 | V0 |
| E-3 | 早期控制台：SBI legacy console putchar / DBCN，在 UART 驱动可用前输出 | `arch::early_putc` | V0、V1 |
| E-4 | 把 `(hartid, dtb)` 交给引导编排序列；v1 断言「到达者即 boot hart」 | `src/syscall/boot_seq.cpp`（`arch` 只依赖 `lib`，见 P12） | V0 |
| E-5 | trap 入口汇编：`sscratch` 交换、保存 31 个 GPR + 5 个 CSR、调用 C++ | `src/arch/riscv64/trap_entry.S` | V5 |
| E-6 | `Trap_frame` 布局冻结（偏移由汇编与 `static_assert` 双向校验） | `include/kernel/arch/trap_frame.h` | V5 |
| E-7 | `scause` 分类（纯）、优先级、S 模式 trap 一律 panic（S4.5） | `src/arch/core_trap.cpp` | V5、V1 |
| E-8 | 时钟中断：`sie.STIE` 置位、每次 `sbi_set_timer(deadline)` 重装、tick 计数 | `arch::timer` | V5、V6 |
| E-9 | 外部中断：读 PLIC claim、转 `dev::on_interrupt(irq)`、complete（**机制在此，语义在 `dev`**） | `arch::plic` | V5、V12 |
| E-10 | 首次进入用户态：写 `satp`、`sfence.vma`、设 `sepc`/`sstatus`、准备用户栈、`sret` | `arch::enter_user` | V8 |
| E-11 | `ecall` 路径：`scause==8` → `sepc += 4` → `dispatch(a7, a0..a5)` → 结果写 `a0` | `src/arch/trap.cpp` | V8、V14 |
| E-12 | syscall 权利需求表（`constexpr`）+ 范围判定（`is_known`）+ 受限调用处置 | `src/syscall/core_rights_table.cpp` | V8、V3b |
| E-13 | 三段式 `dispatch`：① 校验（含用户指针 S4.4）② 能力查找与衰减 ③ 转发 | `src/syscall/dispatch.cpp` | V8、V14 |
| E-14 | 用户指针校验原语 `copy_in` / `copy_out`（`sstatus.SUM` 开关、跨页分段） | `src/arch/uaccess.cpp` | V8、V9 |
| E-15 | 时间源：`rdtime` 读数 → 纳秒换算（纯）；`clock_gettime` / `nanosleep` 的 deadline 计算 | `src/syscall/core_time.cpp` | V5 |
| E-16 | `panic` / `ASSERT`：无 frame（早期）与有 frame（trap 内）两条路径 | `src/lib/panic.cpp` | V1 |
| E-17 | **`init_caps`（信任根）**：定长槽位表 + 安装序列 | `src/syscall/init_caps.cpp`（归属见 §5 P12） | V8、V10、V14 |
| E-18 | 初始用户栈构造：`argc/argv/envp/auxv` 的纯布局函数 | `src/proc/core_stack.cpp` | V8、V10 |

### 1.2 范围外（点明，不展开）

- **M 模式 / 二次引导装载器**：`medeleg/mideleg`、`mcounteren`、`time` 计数器全部由 OpenSBI 配置，内核不写任何 M 模式 CSR；v1 直接由 QEMU `-kernel` 加载内核 ELF（`hw/riscv/virt.c:677–683`），不提供引导协议。
- **SMP**：非 boot hart 停在 M 模式等待 HSM start（`lib/sbi/sbi_hsm.c:165,270`），内核只需处理**唯一到达的 hart**；每 hart trap 栈、IPI、锁序扩展都不做（S1.3）。
- 信号完整语义（`sigaltstack`、`rt_sigtimedwait`）、`ptrace`、`seccomp`、vDSO：不在 S5.3。

---

## 2. 对应接口

### 2.1 纯核心（L1 可测，`src/<m>/core_*.cpp`）

```cpp
// src/arch/core_trap.cpp —— 分类是纯的（F2、F13）
namespace kernel::arch {

enum class Trap_kind : uint8_t {
    User_ecall, Supervisor_ecall, Timer, Soft, External,
    Fetch_page_fault, Load_page_fault, Store_page_fault,
    Illegal_insn, Breakpoint, Other
};

constexpr bool     is_interrupt(uint64_t scause) noexcept { return (scause >> 63) != 0; }
constexpr uint64_t exc_code(uint64_t scause) noexcept     { return scause & 0xFF; }

constexpr Trap_kind classify(uint64_t scause) noexcept {
    if (is_interrupt(scause)) {
        switch (exc_code(scause)) {
        case 1:  return Trap_kind::Soft;
        case 5:  return Trap_kind::Timer;
        case 9:  return Trap_kind::External;
        default: return Trap_kind::Other;
        }
    }
    switch (exc_code(scause)) {
    case 2:  return Trap_kind::Illegal_insn;   case 3:  return Trap_kind::Breakpoint;
    case 8:  return Trap_kind::User_ecall;     case 9:  return Trap_kind::Supervisor_ecall;
    case 12: return Trap_kind::Fetch_page_fault;
    case 13: return Trap_kind::Load_page_fault;
    case 15: return Trap_kind::Store_page_fault;
    default: return Trap_kind::Other;
    }
}
static_assert(classify(0x8000'0000'0000'0005ull) == Trap_kind::Timer);
static_assert(classify(8) == Trap_kind::User_ecall);
static_assert(classify(0x8000'0000'0000'0009ull) == Trap_kind::External);

// 处置决定是纯的：谁被 panic、谁被转发、谁被忽略
enum class Trap_action : uint8_t { Panic, Forward_to_syscall, Notify_dev, Reschedule };
constexpr Trap_action action_for(Trap_kind k, bool from_user) noexcept {   // from_user 由 sstatus.SPP 决定
    return !from_user ? Trap_action::Panic                          // S 模式 trap = 内核 bug（S4.5）
         : k == Trap_kind::Timer    ? Trap_action::Reschedule
         : k == Trap_kind::External ? Trap_action::Notify_dev
         : k == Trap_kind::User_ecall ? Trap_action::Forward_to_syscall : Trap_action::Panic;
}
static_assert(action_for(Trap_kind::Timer, true) == Trap_action::Reschedule);
}
```

```cpp
// src/syscall/core_rights_table.cpp —— 全系统授权策略的第一处（附录 D.3）
namespace kernel::syscall {

// ABI 编号取自 Linux riscv64。**同时登记 S5.3 的名字**：它们在 ABI 上没有编号（Fork/Open/…），
// 仍然进表，因为「S5.3 承诺了什么」必须与「ABI 上叫什么」在同一张表里对照（见 §3、§5 P3）。
enum class Nr : uint32_t {
    Getcwd=17, Dup=23, Dup3=24, Ioctl=29, Mkdirat=34, Unlinkat=35, Faccessat=48, Chdir=49,
    Fchmodat=53, Fchownat=54, Fchown=55, Openat=56, Close=57, Pipe2=59, Getdents64=61,
    Lseek=62, Read=63, Write=64, Newfstatat=79, Fstat=80, Exit=93, ExitGroup=94,
    Nanosleep=101, ClockGettime=113, Kill=129, RtSigaction=134, RtSigprocmask=135, Setgid=144,
    Setreuid=145, Setuid=146, Setresuid=147, Umask=166, Getpid=172, Getppid=173, Getuid=174,
    Brk=214, Munmap=215, Clone=220, Execve=221, Mmap=222, Wait4=260,
    // S5.3 有名、riscv64 无编号者：
    Fork, Open, Pipe, Dup2, Mkdir, Unlink, Stat, Chmod, Chown, Seteuid,
    Count
};
static_assert(static_cast<uint32_t>(Nr::Unlinkat) == 35);   // 编号即 ABI：有名无号者排在真实编号之后

enum class Outcome : uint8_t { Route, Deny, NotYet, Unknown };   // 见 §3：ENOSYS 只来自 Unknown/NotYet
enum class Object_kind : uint8_t { None, Dir, File, Frame, Process, Channel, CharDevice, BlockDevice };

struct Entry {
    Nr            nr;         // Linux riscv64 编号
    Outcome       outcome;    // Route / Deny / NotYet / Unknown
    Object_kind   object;     // 需要哪种能力的对象
    Spec          required;   // 需要哪些权利：**类型随 object 变**（ADR-0006；空集 = 不需要能力）
    bool          lookup;     // S3.7.4 的 Dir::Lookup 前置
};

constexpr Entry      entry_of(Nr n) noexcept;              // 表查找，定义在同文件；下列断言由该定义兑现
constexpr bool       is_known(Nr n) noexcept;              // false → ENOSYS
constexpr bool       is_denied(Nr n) noexcept;             // true  → EPERM
static_assert(entry_of(Nr::Unlinkat).lookup);              // S3.7.4：Create/Unlink 的前置
static_assert(entry_of(Nr::Fchmodat).outcome == Outcome::Deny);
static_assert(entry_of(Nr::Fork).outcome == Outcome::Unknown);   // riscv64 无 __NR_fork；用 Clone 覆盖
}
```

```cpp
// src/cap/core_rights.cpp —— 记法是占位的：**正式形态以 ADR-0006 与 05-ipc-cap.md §2 为准**
//（每对象类型各自 Spec、不提供 operator|；设计参考 §1 已被队长标注为与 ADR-0006 冲突而作废）。
// 此处只落实一件事：**构造与派生是两个名字**，C3 因此不靠运算符自律（§5 P1）。
namespace kernel::cap {
constexpr uint8_t dbit(Dir_r r) noexcept { return uint8_t(1u << static_cast<unsigned>(r)); }
template <Dir_r... Rs> constexpr Dir_spec dir() noexcept { return { uint8_t((dbit(Rs) | ...)) }; }
constexpr Dir_spec narrow(Dir_spec a, Dir_spec b) noexcept { return { uint8_t(a.bits & b.bits) }; }
static_assert((narrow(dir<Dir_r::Lookup, Dir_r::Read>(), dir<Dir_r::Lookup>()).bits & dbit(Dir_r::Read)) == 0);
}
```

### 2.2 副作用外壳（L2/L3）

```cpp
// include/kernel/arch/trap_frame.h
namespace kernel::arch {
struct Trap_frame {            // 31 GPR（按 x1..x31 顺序，偏移 = (x−1)×8）+ 5 CSR = 288 字节，16 字节对齐
    uint64_t ra, sp, gp, tp, t0, t1, t2, s0, s1, a0, a1, a2, a3, a4, a5, a6, a7;   // 17
    uint64_t s2, s3, s4, s5, s6, s7, s8, s9, s10, s11, t3, t4, t5, t6;            // 14
    uint64_t sepc, sstatus, scause, stval, sscratch;                              // 5
};
static_assert(sizeof(Trap_frame) == 288);

[[noreturn]] void enter_user(Trap_frame& f, Phys_addr satp_root, uint64_t entry,
                             uint64_t user_sp) noexcept;      // V8：首次 sret
[[noreturn]] void panic(Str msg, Trap_frame const* f) noexcept; // f == nullptr：早期 panic
}
// include/kernel/arch/timer.h
namespace kernel::arch {
constexpr uint64_t   us_to_ticks(uint64_t us, uint64_t freq) noexcept;   // 纯
Result<uint64_t, Err> now_ticks() noexcept;                              // rdtime
Result<void, Err>     set_deadline(uint64_t ticks) noexcept;             // sbi_set_timer
}

// include/kernel/syscall/dispatch.h
namespace kernel::syscall {
struct User_args { uint64_t a0, a1, a2, a3, a4, a5; };  // 参数在 a0–a5；a7 = 调用号；a6 不参与
Result<int64_t, Err> dispatch(Nr n, User_args const& a) noexcept;  // C1 唯一入口；成功写 a0，失败写 −errno
}
```

**对象类型与所需权利**（S3.7.2 / S3.7.3；`—` 表示不涉及能力）：

| syscall | 对象类型 | 所需权利 | 前置（S3.7.4） |
|---|---|---|---|
| `read` / `lseek` / `getdents64` | `File` / `Dir` | `Read`（`lseek` 另需 `Seek`） | — |
| `write` | `File` / `CharDevice` | `Write` | — |
| `openat` | `Dir` → 结果的 `File` | `Lookup`；`flags` 含写则新 `File` 需 `Write` | 需要 `Dir::Lookup` |
| `close` / `dup` / `dup3` | 任意 fd | 无专属权利 | `dup` 需通用权利 `Duplicate` |
| `mkdirat` / `unlinkat` | `Dir` | `Create` / `Unlink` | **需 `Lookup`** |
| `newfstatat` / `fstat` | `File` / `Dir` | `GetAttr`（`Dir` 用 `Read`） | — |
| `mmap` / `munmap` / `brk` | `AddressSpace`（无权利） | —（见 §5 P6） | — |
| `clone`（= S5.3 的 `fork`） | `Process` | `Spawn` | 子集约束（C2 途径 1） |
| `execve` | `Process` + `File` | `Spawn` + `Execute` | — |
| `wait4` / `kill` | `Process` | `Wait` / `Signal` | — |
| `pipe2` | `Channel`（新建） | `Send`/`Recv` 由创建者自授 | — |
| `ioctl` | `CharDevice` | **未定**（见 §5 P5） | — |
| 其余（`getpid`、`clock_gettime` 等） | — | 空集 | — |

---

## 3. 完备性论证：S5.3 每一条的落点

**编号一栏取 Linux riscv64（`include/uapi/asm-generic/unistd.h`）**——本项目对外 ABI 的定义（S1.2）。S5.3 用的是 POSIX **名字**，两者在 riscv64 上**不是一一对应**，这是本节最重要的结论；表中「libc 的 X 走 Y」是由 ABI 缺号推出的**必然包装**，具体形式须在 L3 实测确认。

| S5.3 名字 | riscv64 实际编号 | 落点 | 验收项 | 备注 |
|---|---|---|---|---|
| `read` / `write` | 63 / 64 | `File`/`CharDevice` 的 `Read`/`Write` 转发 | V8、V11 | 控制台输出即 `write` 路径 |
| `open` | **不存在** | 必须由 `openat`(56) 覆盖 | V11 | libc 的 `open()` 走 `openat(AT_FDCWD,…)` |
| `openat` | 56 | `Dir::Lookup` + `fs::openat` | V11 | — |
| `close` / `lseek` | 57 / 62 | 释放槽位（计数 -1）／ `File::Seek` | V11 | `close` 不需要权利 |
| `brk` / `mmap` / `munmap` | 214 / 222 / 215 | `vm`（帧能力的映射与解映射） | V9 | — |
| `fork` | **不存在** | 必须由 `clone`(220) 覆盖 | V10 | asm-generic 无 `__NR_fork`；libc 的 `fork()` → `clone(SIGCHLD)` |
| `execve` | 221 | `proc::exec` | V10 | — |
| `wait4` | 260 | `Process::Wait` | V10 | — |
| `exit` | 93 | — | V8 | libc 的 `exit()` 实际用 `exit_group`(94) → **必须一并实现** |
| `getpid` / `getppid` | 172 / 173 | — | V8 | — |
| `pipe` | **不存在** | 必须由 `pipe2`(59) 覆盖 | V13 | libc 的 `pipe()` → `pipe2(…, 0)` |
| `dup` / `dup2` | 23 / **不存在** | `dup`(23)；`dup2` 由 `dup3`(24) 覆盖 | V13 | — |
| `getcwd`/`chdir`/`mkdir`/`unlink` | 17/49 / **不存在** / **不存在** | `Dir::Lookup`；后两者另需 `Create`/`Unlink`，由 `mkdirat`(34)/`unlinkat`(35) 覆盖 | V11 | `mkdir`/`unlink` 均需前置 `Lookup` |
| `getdents64` | 61 | `Dir::Read` | V11 | — |
| `newfstatat` / `fstat` | 79 / 80 | `File::GetAttr` | V11 | `stat()`(无编号) 由 libc 走 `newfstatat` |
| `clock_gettime` / `nanosleep` | 113 / 101 | `arch::now_ticks` + 纯换算；deadline → `sched` | V5、V6 | 与 `sched` 的关系见 §4 A5 |
| `ioctl` | 29 | 表内**按必要项白名单** | V8、V14 | 权利表达**未定**（§5 P5） |
| `rt_sigaction` / `rt_sigprocmask` / `kill` | 134 / 135 / 129 | `proc::sigaction` / `proc::sigmask` / `Process::Signal` | V13 | 设计参考 7.1 的枚举**漏了 `rt_sigprocmask`**（§5 P7） |
| `chmod`/`chown`/`setuid`/`setgid`/`seteuid` | **均不存在此名** | **`Deny` → `EPERM`** | — | 实际编号：`fchmodat`(53)、`fchownat`(54)/`fchown`(55)、`setuid`(146)/`setreuid`(145)/`setresuid`(147)、`setgid`(144)/`setregid`(143)/`setresgid`(149)；`seteuid` 由 libc 走 `setresuid`。**必须显式登记进表**，否则 `EPERM` 分支永远不可达（§5 P3） |
| `SCM_RIGHTS`（S5.3 正文提到） | `sendmsg`(211) / `recvmsg`(212) | **不在 S5.3 清单** → V13 无法验收（§5 P2） | V13 | — |

**建议的处置三态**（表内可断言，§2.1）：

- `Unknown`（不在 S5.3 清单）→ `ENOSYS`。**这是 `ENOSYS` 的唯一来源**，判据单一、可机械检查。
- `Deny`（清单内、能力模型下永远不可满足）→ `EPERM`，清单固定为身份/属主类：`fchmodat`、`fchownat`、`fchown`、`setuid`、`setgid`、`setreuid`、`setregid`、`setresuid`、`setresgid`、`umask`(166)、`chroot`(51)、`sethostname`(161)、`setdomainname`(162)。
- `NotYet`（清单内、v1 尚未实现）→ `ENOSYS` **且**必须在本文档列名；不允许静默出现。

**为什么是 `EPERM` 而不是 `ENOSYS`**：`ENOSYS` 的语义是「此调用不存在」，与「范围外一律 `ENOSYS`」（S5.3）冲突时会掩盖「不可能实现」；而 `EPERM` 诚实表达「调用存在、任何能力配置都不能满足」——这正是 C1 的推论。**对称的问题在只读一侧**：`getuid`(174)/`geteuid`(175)/`getgid`(176)/`getegid`(177) **也不在 S5.3 清单**，按本方案一律 `ENOSYS`；但 busybox 的 `id` 与 `ls -l` 会调用它们，且这与附录 D.2 冲突 1（`st_mode` 必须合成）是同一处未决问题——须一并裁决（返回合成的假 uid，还是 `ENOSYS`）。

---

## 4. 可扩展性分析

### A. 该留扩展点

| # | 扩展点 | 为什么现在留 | 现在不做会怎样 |
|---|---|---|---|
| A1 | trap 分类与处置用**纯表 + 纯函数**（§2.1），入口汇编只做保存与跳转 | 加一类 trap（如将来需求分页、`SIGILL`）只改 `core_trap.cpp` 一处 | `switch` 散落在汇编与外壳里，加一类要改三处 |
| A2 | `Trap_frame` 尾部预留 FP/向量区（`static_assert(sizeof)` 冻结） | FP 上下文是否保存见 §5 P4；预留后加 33 个 FP 槽位不改汇编偏移约定 | 改帧布局 = 改汇编 + 改所有偏移断言 |
| A3 | syscall 表**数据驱动**（`Entry` 数组而非 `switch`） | 加 syscall = 表加一行 + 一个转发函数 | 每加一条要在 `dispatch` 里插一个 `case` 与一段 `if` |
| A4 | SBI 调用薄封装（`arch::sbi::{set_timer, console_putc}`） | 换 H 扩展 / VSBI / Sstc 时上层不动 | `ecall` 内联在业务代码里，换环境要全改 |
| A5 | 时钟源抽象：`nanosleep` 只依赖「deadline + 唤醒」，不依赖具体时钟源 | 现在 `rdtime` + `sbi_set_timer`（SBI `ext-time.adoc`）；将来可用 `stimecmp`（hart 支持 Sstc 时 OpenSBI 置 `menvcfg.STCE`，`lib/sbi/sbi_hart.c:136`；QEMU virt 是否支持**未定**）或 RTC | 时间源硬编码在 `syscall` 里 |
| A6 | 用户内存访问统一走 `copy_in` / `copy_out` | 将来加需求分页 / COW 只改一处；S4.4 的校验点唯一 | 每处各自解引用用户指针 → 必然漏检 |
| A7 | 初始用户栈（`argc/argv/envp/auxv`）做成 `proc` 的**纯函数** | 纯 → L1 可测（V8）；加 `AT_HWCAP` 等只改数据表 | 构造散在 `exec` 外壳里，只能靠 QEMU 调试 |

### B. 过早设计（明确不做）

| # | 项 | 为什么不现在做 |
|---|---|---|
| B1 | 运行期 syscall 注册/表修补 | 无场景；且破坏 F13「能在编译期算的不在运行期算」，表就不再可审查 |
| B2 | 通用 signal frame（`sigaltstack`、`rt_sigtimedwait`、完整 `ucontext`） | S5.3 只承诺 `rt_sigaction/rt_sigprocmask/kill`；通用 frame 是 V13 之后的独立工作项 |
| B3 | SMP 启动协议、每 hart trap 栈、IPI | S1.3 范围外；现在写会锁死单 hart 假设的接口形态 |
| B4 | 二次引导装载器、M 模式代码（自建固件替代 OpenSBI） | QEMU `-kernel` 直接加载 ELF（`hw/riscv/virt.c:679–683`）；OpenSBI 已提供 `TIME`/`IPI`/控制台，两者 v1 均无收益 |
| B5 | vDSO / 用户态 `rdtime` 快路径 | 需要页表与 ELF 布局都稳定后才有意义；现在做是把两件事耦合 |

---

## 5. 与标准的符合性 + 发现的问题

### 5.1 符合性

| 条款 | 本文档的落点 |
|---|---|
| **C1 无环境权威** | `dispatch` 是唯一入口（S5.2）；授权只在两处：权利需求表（§2.1）+ `init_caps`（§6）。CI 可扫描 `src/syscall/` 与 `src/arch/` 中 `uid/gid/root/is_privileged/euid` 关键词为空 |
| **C2 三途径穷尽** | 引导创建 = 途径 0（`init_caps`）；继承 = `clone` 的子集约束；派生 = `cap::derive`；通道 = `pipe2`/`sendmsg`。表中**不存在**按名查找能力的项 |
| **C3 单调衰减** | trap 层不做权利运算；表只声明「需要什么」，衰减由 `cap` 完成。**但见 P1** |
| **C4 / C5** | 表用 `Object_kind` + `Rights` 的编译期常量表达（不是整数掩码）；fd 是能力别名，`dispatch` 不做第二套权限状态 |
| **S3.2 / S3.7.4 / S4.6** | `syscall → sched`/`dev` 均允许，trap 机制不 include 具体驱动；前置关系（`Lookup`）在表里，不在 `dispatch` 的 `if` 里；trap 上下文的锁 level 写入锁序表（位置**未定**，见 U4） |
| **S4.4 / S4.5 / S4.7** | 用户指针校验是第 ① 段且原语唯一（A6）；可预期失败 `Result`、不变式破坏 `panic`（**不用 `panic` 处理用户输入**）；分类/处置/换算/栈布局全在 `core_*.cpp` + `static_assert`（F2、F13），外壳薄（F11、F12） |
| **S5.2–S5.4** | 见 §3；范围外一律 `ENOSYS` |
| **S6.4** | V0/E-1..E-4、V1/E-3,E-16、V3b/E-12、V5/E-5..E-9、V6/E-8、V8/E-10..E-14、V9/E-14、V10/E-17,E-18、V11/§3、V12/E-9、V13/§3、V14/§3（V2/V3/V4/V7 属其他子系统，本文件只提供前置） |

### 5.2 发现的问题

| # | 严重度 | 问题 | 需要的动作 |
|---|---|---|---|
| P1 | **高** | 设计参考 §1.1 说「`intersect` 是**唯一**的组合子——没有 `union`」，但同文件 §7.2 与标准附录 E.2/E.12 都用 `only(a) \| only(b)` 构造权利集与 `attenuate`。「构造」与「派生」共用一个 `\|` 运算符，C3 的编译期保证被削弱 | 构造与派生拆成两个名字，`Spec` 不提供 `operator\|`（§2.1 已给出形态；设计参考抬头已由**队长标注**该矛盾为已知作废项，正解取 ADR-0006 + 05-ipc-cap.md §2）。需 ADR（接口形态） |
| P2 | **高** | V13 要求 `SCM_RIGHTS` 能力传递，但 S5.3 清单**没有 `sendmsg`/`recvmsg`**，按 S5.3 一律 `ENOSYS` → V13 不可验收 | 走 S0.3 把 `sendmsg`(211)/`recvmsg`(212) 补入 S5.3，或明确 V13 改用其他传递路径 |
| P3 | **高** | riscv64 上 `fork`/`open`/`pipe`/`dup2`/`mkdir`/`unlink`/`stat`/`chmod`/`chown`/`seteuid` **没有对应编号**；S5.3 的名字必须翻译成 `clone`/`openat`/`pipe2`/`dup3`/`mkdirat`/`unlinkat`/`newfstatat`/`fchmodat`/`fchownat`/`setresuid`。若照名字建表，静态 busybox 在 V14 会大面积 `ENOSYS` | 表以**编号**为主键、S5.3 名字为注释列；把「名字 → 编号」的映射写进 §3 并纳入验收 |
| P4 | 中 | `sstatus.FS` 未定：若保持 `FS=0`，用户态 FP 指令产生 `scause=2`，而**非法指令不会委派到 S 模式**（`lib/sbi/sbi_hart.c:200–205` 只委派 0/3/8 + 页错误），失败会落到 M 模式、不可诊断；若开启 FP 则 `Trap_frame` 必须保存 32 个 FP 寄存器 + `fcsr` | 二选一并写 ADR；建议 v1 全量保存 FP（代价 ~264 B/帧，换来确定性） |
| P5 | 中 | `ioctl` 的「必要项」在 S3.7 里**没有权利可挂**：`CharDevice` 只有 `Read`/`Write`，无法表达「谁能控制终端」。而 busybox `sh` 需要 `TCGETS`/`TIOCGWINSZ` | 要么为 `CharDevice` 增 `Control` 权利（须 ADR 改 S3.7），要么明确 `ioctl` 在 `read`/`write` 权利下按白名单放行并记录该偏离 |
| P6 | 中 | `mmap`/`brk` 隐含「无上限的物理内存分配权」，这是一个**没有能力表达的权力**（C1 的 DoS 面）。seL4 用 `Untyped` 能力解决，本系统 v1 没有 | v1 接受并记录为已知偏离；扩展点：将来引入 `Cap<Frame>` 分发或配额 |
| P7 | 中 | 设计参考 §7.1 的 `Syscall` 枚举**漏了 S5.3 明确列出的 `getppid` 与 `rt_sigprocmask`**，且把 `Count` 与真实调用混排（`RtSigaction, Kill, Count`）；`Pipe`/`Dup2`/`Mkdir`/`Unlink` 等 ABI 上不存在的名字也进了同一枚举而性质未标注 | 枚举按 §2.1 补齐并区分「有编号」与「仅 S5.3 名字」；`Count` 单独置末 |
| P8 | 中 | 设计参考 §7.1 的 `Needs { Rights rights; bool needs_lookup; }` 无法表达三态（`Route`/`Deny`/`Unknown`）与多权利组合；§7.2 的 `dispatch` 又把前置关系写回 `if (need.needs_lookup && !cur->can_lookup())`，违反其自身「表驱动」原则；且 `cur->can_lookup()` 不指明**对哪个对象** | 用 §2.1 的 `Entry` 结构 + 前置都在表内 |
| P9 | 中 | OpenSBI 进入 S 模式前把 `stvec` 写成**入口地址**、`sstatus.SIE=0`、`satp=0`（`lib/sbi/sbi_hart.c:1067–1070`）。因此 `_start` 之后、重设 `stvec` 之前发生的任何 trap 会**重入 `_start`**（表现为死循环而非可诊断的 panic） | E-1 的「第一件事」必须是写 `stvec`；并把「未设 `stvec` 前禁止一切可能 trap 的指令」写进编码约定 |
| P10 | 低 | `init_caps` 草案（设计参考 §7.2）只给 root `Lookup\|Read`，但 S5.3 含 `mkdir`/`unlink`；只读根会让它们在 V11/V12 恒 `EPERM`，且没有第二个主体能拿到写权限 | 见 §6 的完整草案 |
| P12 | **高** | 设计参考 §7 把入口放在 `src/boot/`，但 **`boot` 不在 S3.1 的模块清单里**（S3.2 矩阵也没有它的行列），而 S7.1 要求「所属模块必须是 S3.1 中的模块」；照此落地即违反 S7.1 | 入口点/trap 入口归 **`arch`**（S3.1 已列「trap 入口、上下文切换、时钟、SBI 调用」）；`init_caps` 的安装归 **`syscall`**（该行依赖 ✓ 全部）；`src/boot/` 不再作为模块目录。`arch` 只能依赖 `lib`（S3.2），**因此 `_start` 无法直接驱动 `dev`/`fs`/`proc` 的初始化**，编排点必须是唯一能依赖全部模块的 `syscall`。**与 05-ipc-cap.md 的 F1 是同一问题的两面** |
| P11 | 中 | 权利若按**单一扁平枚举**表示，`Cap<File>` 可携带 `Frame::Map`——**ADR-0006 §十 已明确否决该形态**，设计参考 §1 也因此被队长标注作废（2026-10-12，见该文件抬头）。本文件 §2.1/§6 的 `Spec` 记法只是占位 | 以 ADR-0006 + 05-ipc-cap.md §2（每对象类型各自 `Spec`、不提供 `operator\|`、通用权利用 `GKeep` 哨兵显式保留）为准落地 |

---

## 6. `init_caps`（信任根）完整草案

**定位**：全系统授权策略的第二处（附录 D.3 第 1 条）。信任根有**两侧**：内核侧持有的「原始」能力，与交给 init 的**衰减副本**（S3.7.4：`derive` 请求超出源时静默降级）。

```cpp
// src/syscall/init_caps.cpp   （归属见 §5 P12）
namespace kernel::boot {

// 记法占位：权利集由**各对象类型自己的构造器**产出（ADR-0006；形态见 05-ipc-cap.md §2）。
constexpr Dir_spec   Dir_all    = dir<Dir_r::Lookup, Dir_r::Read, Dir_r::Create,
                                      Dir_r::Unlink, Dir_r::RenameSource, Dir_r::RenameTarget>();
constexpr Char_spec  Console_rw = char_dev<Char_r::Read, Char_r::Write>();
constexpr Block_spec Block_rw   = block_dev<Block_r::Read, Block_r::Write>();
constexpr Proc_spec  Proc_self  = proc<Proc_r::Signal, Proc_r::Wait, Proc_r::Spawn>();

// —— 内核侧：内核不是上帝视角，它也同样持有能力（附录 D.3 第 5 条）——
// 三项「原始」能力：来源槽位为「无」（S3.7.5 引导创建），是 V3b 父链的起点，也是上面衰减的源。
struct K_grant { Object_kind kind; Spec rights; };   // rights 的类型随 kind 变（ADR-0006）
constexpr K_grant Kernel_grants[] = { { Object_kind::Dir, Dir_all },
                                      { Object_kind::CharDevice, Console_rw },
                                      { Object_kind::BlockDevice, Block_rw } };
static_assert(sizeof(Kernel_grants) / sizeof(K_grant) == 3);

// —— 用户侧：交给 init 的那一份。槽位定长、权利编译期常量、逐条可审查 ——
enum class Slot : uint8_t { Null, Root_dir, Disk_root, Console, Self_proc, Count };

struct Grant { Slot slot; Spec rights; GenericSet gen; };  // gen：通用权利**显式保留**，不被衰减清空

// 每个非 Null 槽位都能指出「删掉它哪条验收项会红」。这就是信任根的全部内容。
constexpr Grant Init_grants[] = {
    { Slot::Root_dir,  Dir_all,    only(Generic::Duplicate) },
    { Slot::Disk_root, Dir_all,    only(Generic::Duplicate) },
    { Slot::Console,   Console_rw, only(Generic::Duplicate) },
    { Slot::Self_proc, Proc_self,  only(Generic::Duplicate) },
};
static_assert(sizeof(Init_grants) / sizeof(Grant) == 4);

} // namespace kernel::boot
```

```cpp
// 安装序列（外壳，唯一一处把槽位写进 init 的能力空间）

Result<void, Err> install_init_caps(Cap<Process> const& init,
                                    Cap<Dir> const& root,        // 由 VFS 在启动时确定
                                    Cap<Dir> const* disk_root,   // 探测到可写块设备时才非空
                                    Cap<CharDevice> const& console) noexcept {
    auto g = init->caps();                                       // 目标能力空间
    if (auto r = g.install(Slot::Root_dir, root.attenuate(Dir_all)); !r) return r.error();
    if (disk_root) {
        if (auto r = g.install(Slot::Disk_root, disk_root->attenuate(Dir_all)); !r) return r.error();
    }
    if (auto r = g.install(Slot::Console, console.attenuate(Console_rw)); !r) return r.error();
    return g.install(Slot::Self_proc, init.attenuate(Proc_self));
}
```

**通用权利只给 `Duplicate`、不给 `Transfer`**（S3.7.1）。`dup`/`dup2`/`dup3` 需要 `Duplicate`（S5.3 承诺），而 `Transfer` 只在**由进程自己创建**的 `Channel`（`pipe2`）上给——这恰好是 V13 传递 fd 所需的场合。于是「把整个根目录当礼物递给别的进程」这条路在信任根上就被封死了。

### 6.1 为什么不能再短

| 槽位 | 删掉的后果（指向具体验收项） |
|---|---|
| `Root_dir` | `openat`/`chdir`/`getcwd`/`getdents64` 全部失败 → **V11 无法验收**，V14 的 `sh` 连 `/bin` 都进不去 |
| `Console` | init 没有 stdout → **V0–V14 的 L2/L3 全部不可演示**（串口匹配是本项目的判定手段） |
| `Self_proc::Spawn` | `fork`(=clone)/`execve` 失败 → **V10、V14 失败** |
| `Self_proc::Wait` | `wait4` 恒 `EPERM` → 子进程无法回收，`sh` 执行一条命令即卡死 → **V14 失败** |
| `Self_proc::Signal` | `kill` 失败 → **V13 的信号部分失败** |
| `Disk_root` | `virtio-blk` 上的可写文件系统没有主体能访问 → **V12 无法验收** |

### 6.2 为什么不能再长

1. **v1 没有能力撤销（S1.3）**。引导时多给一条 = **永久**多给一条，这是把 `init_caps` 压到最小的机制性理由，而不是风格偏好。
2. **不给 `Thread`**：S3.7.3 规定 v1 不向用户授予；给了就等于「枚举 tid 即可 kill」。
3. **不给 `Channel` / `AddressSpace`**：通道由 init 自己 `pipe2` 创建（C2 途径 2 的自我派生），预置通道等于给所有进程一个「给 init 发消息」的环境权威；`AddressSpace` 无权利、持有即全权（S3.7.3），只在内核内部持有。
4. **不给别的进程的 `Process` 能力**：init 只能对自己 `Signal`/`Wait`。要给别的进程发信号，只能走 C2 途径 1（`clone` 时派生）或途径 3（`sendmsg`）——**这正是 C2「三途径穷尽」的可见证明**：信任根里没有第二条捷径。
5. **不给 `Frame`/DMA/PLIC/`BlockDevice` 能力**：DMA 帧与块设备能力由内核（`dev` + `fs`）持有，中断不向用户授予（v1 的 I/O 以轮询完成）；用户只看到**挂载后的 `Dir`**，这正是 04-dev.md U7 的答案——引导时设备能力的分配点在内核侧，不在 `init_caps` 的用户侧。
6. **`Root_dir` 给全六项而不是「只读两项」**：目录的**只读性属于文件系统属性**（initramfs 的挂载属性），不属于授权策略。若用「缺权利」表示只读，同一个根目录会在 V11（只读）与 V12（可写）拿到不同权利，信任根就变成了会漂移的东西；而 C5 明确要求 POSIX 层不存储独立权限状态。写被拒应当来自 `fs` 的 `EROFS`，而不是来自能力缺失。

---

## 7. 未定项清单

| # | 未定项 | 原因 |
|---|---|---|
| U1 | `Trap_frame` 是否含 FP 区（§5 P4） | 取决于「v1 用户态是否用 FP」，须实测静态 busybox |
| U2 | `satp` 的 ASID 分配策略；`ioctl` 的必要项白名单与权利归属（§5 P5） | 前者 v1 单地址空间可先全 0；后者与 S3.7 的权利集不闭合，须 ADR |
| U3 | `CLOCK_REALTIME` 的时间源 | QEMU virt 有 goldfish RTC，但 v1 无 RTC 驱动；建议先只支持 `CLOCK_MONOTONIC` |
| U4 | trap 上下文的锁 level 在锁序表中的位置 | 属 S4.6 的锁序表，须与 `sched`/`cap` 一起定 |
| U5 | `riscv_flush_icache` 的编号与其在 v1 的处置 | **未找到一手来源**确认编号；v1 按范围外 → `ENOSYS`，但须实测 busybox 是否调用 |
| U6 | 汇编与 `static_assert` 共享偏移的具体机制 | 备选：生成头文件 / `-fdump-record-layouts` 校验脚本；v1 可先手工同步 + `static_assert` |
