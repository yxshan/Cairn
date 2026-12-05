#ifndef KERNEL_PROC_PROC_HPP
#define KERNEL_PROC_PROC_HPP

/**
 * @brief proc：进程 —— 执行体、地址空间、能力空间与 pid 记录的组合（参见 V10）。
 *
 * @resp    登记与查找进程、主进程与子进程的创建、能力继承、fd 表与打开文件描述表、
 *          信号状态与投递、当前工作目录、生命周期（僵尸、收尸、丢弃），以及
 *          用户半边的地址空间复制与释放。
 * @nonresp 不调度（那是 `sched`）、不定义能力语义（那是 `cap`）、不解析文件
 *          （那是 `fs`）：本模块只把它们的句柄按进程组织起来。
 * @onfail  失败用 `Optional` / `Result` / `No_pid` 表达（表满、没有该子进程、
 *          复制失败等），由系统调用层翻译成 errno；本模块不 panic。
 *
 * @note v1 的进程 = 一个 `tcb` 执行体 + 一个 `vm::Address_space` + 一个 `cap::Space`
 *       + 一格 pid / 父进程 / 退出码。
 * @note "当前是哪个进程"从 `tcb::user_data` 取：`tcb` 不知道那格数据是 pid，
 *       依赖方向仍是 `proc` 指向 `tcb`。
 */

#include <kernel/cap/space.hpp>
#include <kernel/proc/signal.hpp>
#include <kernel/lib/core_optional.hpp>
#include <kernel/lib/core_result.hpp>
#include <kernel/lib/types.hpp>
#include <kernel/tcb/tcb.hpp>
#include <kernel/vm/address_space.hpp>

namespace kernel::proc {

using Pid = lib::u32;
inline constexpr Pid No_pid = 0;
/** @brief 进程表的容量（容量依据参见 P0-3）。
 * 依据【一手】：`a|b|c` 就是 3 个子进程 + shell + init = 5 个执行体，而旧值 6
 * 已经贴上限；再加上"父不 `wait` 的僵尸"这条既有泄漏，busybox 反复 fork
 * 会很快耗尽。`Proc` ≈ 9 KiB（其中 `cap::Space` 按值 256×32 B = 8 KiB），
 * 16 个的话 `.bss` ≈ 145 KiB —— 在 512 MiB 的机器上无关紧要。 */
inline constexpr lib::usize Max_procs = 16;

/** @brief trap 栈的页数（进程陷入内核后实际使用的那个栈）。
 *
 * 为什么不能是 1 页（数字按 544 B 的帧量过，并按最终二进制重量核对 ——
 * 544 B 的帧形状见 ADR-0020，参见之）：
 * `arch_trap_entry` 把 `sp` 放在 `ttop - sizeof(Trap_frame)`（544 B），
 * 之后 execve 路径的实测最深调用链是
 *   `arch_trap_entry` 544 + `arch_dispatch_trap` 16 + `on_user_ecall` ≈2976 +
 *   `exec_into` 1584 + `vm::load_elf` 256 + `vm::alloc_frame` 16 = 5392 B，
 * 而 1 页只有 `4096 B`，所以 execve 期间会越界 1296 B、写穿 trap 栈页，
 * 落进它下面那一物理相邻帧（可能是页表帧、别的进程的栈）。2 页就是 8192 B（余量 2800 B）。
 * `exec_into` 里另有水位自检（KASSERT，判据写成 `+ sizeof(arch::Trap_frame)`），
 * 把"够不够"变成每次 execve 都查的不变式。
 *
 * 另一个约束：这几页必须物理连续（入口按 VA 连续递减压栈，直映射是恒等的），
 * 所以分配一律走 `vm::alloc_frame_run`，不能逐帧 `alloc_frame`。 */
inline constexpr lib::usize Trap_stack_pages = 2;

/** @brief 一个进程的 trap 栈栈顶（direct-map VA）。
 * `arch_enter_user` 要求帧放在 `trap_stack_top(...) - sizeof(Trap_frame)` 处。 */
[[nodiscard]] inline lib::u64 trap_stack_top(vm::Phys_addr base) noexcept
{
    return vm::direct_kva(base.raw) + Trap_stack_pages * vm::PAGE_SIZE;
}

enum class State : lib::u8 { Unused = 0, Live, Zombie };

/* 按值取的快照：不把裸指针放出模块（参见 F10）。 */
/** @brief fd 表容量（容量依据参见 P0-3）。旧值 8（0/1/2 保留，只有 5 个可用）连
 * `sh` 的一条两段管道（0/1/2 + 两个管道端 = 5~7）都不够。 */
inline constexpr lib::u64 Max_fds = 32;

/** @brief 当前工作目录的最大长度（与 `fs` 的条目名同一量级；`fs` 的那个常量在这里
 * 不能引 —— `proc` 不依赖 `fs`）。 */
inline constexpr lib::usize Max_cwd = 256;

//  一个打开的文件（v1 只读）。存归档条目偏移而不是裸指针 ——
// `Snapshot` 会按值跨模块传出，裸指针会违反 F10（参见之）。
/** @brief 普通文件的共享打开描述；fd 权利与 cloexec 不属于共享状态。
 * @note 独立 open 分配新描述，dup/fork/SCM_RIGHTS 保留同一描述的引用。
 *       ID 含代数，关闭最后一个 fd 或消息引用才回收；不降级为私有偏移。
 * @see ADR-0029
 */
inline constexpr lib::u64 Max_ofds = 32;
inline constexpr lib::u64 Ofd_capacity = Max_procs * Max_ofds;

/** @brief `File_desc.kind` 的取值（相关整理参见 t13 的 G2）。0/1/2 也是真表项（`Console`）——
 *   由 `create_root` 铸造成 `Console`。
 *   旧实现里 0/1/2 从来没有表项，`fd_read` 的 `kind == 4` 分支是死代码，
 *   而 `dup3(1, 2)`（shell 的 `2>&1`）因为 fd 1 不存在而回 `-EBADF`。 */
inline constexpr lib::u8 Fd_kind_unused  = 0;
inline constexpr lib::u8 Fd_kind_file    = 1;
inline constexpr lib::u8 Fd_kind_channel = 2;
inline constexpr lib::u8 Fd_kind_dir     = 3;
inline constexpr lib::u8 Fd_kind_console = 4;   // 控制台字符设备，读写分别按能力检查

struct Ofd {
    bool     used   = false;   // F14
    lib::u64 offset = 0;
    bool     append = false;
};

struct File_desc {
    bool         used    = false;  // F14
    lib::u8      kind    = Fd_kind_unused;   // 见上面的 Fd_kind_* 常量
    bool         cloexec = false;  // B3-1：`O_CLOEXEC`/`FD_CLOEXEC`（`dup3`/`fcntl`）
    lib::u64     ofd     = 0;      // 普通文件的全局描述 ID（含代数）；其他种类为 0
    lib::u64     offset  = 0;      // 目录游标；普通文件不得用作 OFD 降级
    lib::u64     object  = 0;      // 对象标识（`fs` 条目偏移 / `ipc` 通道下标）
    lib::Slot_id cap{};            // **后端的能力**（C5：fd 是能力的视图）
};

/* ---- 普通文件的共享打开描述（内核全局有界池）---- */

/** @brief 分配一份打开描述。成功接管文件引用，最后释放时调用 drop；失败仍由调用方持有。 */
using File_drop = void (*)(lib::u64) noexcept;
[[nodiscard]] lib::u64 ofd_alloc(lib::u64 file = 0, File_drop drop = nullptr) noexcept;
/** @brief 读取共享偏移和状态副本；无效或陈旧 ID 返回空，不授予文件操作权。 */
[[nodiscard]] lib::Optional<Ofd> ofd_get(lib::u64 id) noexcept;
/// @brief 写回有效描述的共享状态；调用者须持有引用，当前在无让出的 syscall 内串行使用。
void ofd_set(lib::u64 id, Ofd value) noexcept;
/// @brief 为 fd 或排队消息保留引用；传入无效 ID 属于内部协议错误。
void ofd_retain(lib::u64 id) noexcept;
/// @brief 释放一份拥有引用，最后引用消失后描述可复用。
void ofd_release(lib::u64 id) noexcept;
/// @brief 在用描述数，供资源基线自检；不是引用总数。
[[nodiscard]] lib::usize ofds_in_use() noexcept;

/// @brief 取一个 fd 表项的副本；fd 越大或未使用则返回空 Optional。
[[nodiscard]] lib::Optional<File_desc> fd_get(Pid pid, lib::u64 fd) noexcept;
/// @brief 写回 fd 并维护其 OFD 引用：先保留新引用再释放旧引用；不转移入参引用。
void fd_set(Pid pid, lib::u64 fd, File_desc d) noexcept;

struct Snapshot {
    Pid      pid       = No_pid;      // F14
    Signal_state sig{};               // 信号状态（V13/A1）
    Pid      parent    = No_pid;
    State    state     = State::Unused;
    lib::u64 exit_code = 0;
    lib::u32 killed_by = 0;            // 0 = 正常退出；其余 = 信号编号
    lib::Slot_id self_cap{};           // 自己那份 `Cap<Process,…>`（在自己空间里）
    lib::Slot_id root_dir_cap{};       // 自己空间里那份 `Cap<Dir>`（`/`，7 个权利全给）
    lib::Slot_id parent_cap{};         // **父进程**空间里指向本进程的那份
    //  当前工作目录（`chdir` 落地）。空串按 `/` 读：新进程没有显式设过，
    // 而把它初始化写在四个创建路径上（root/child/clone/exec）迟早漏一个。
    char       cwd[Max_cwd]{};         // F14
    lib::u64 entry     = 0;
    lib::u64 stack_top = 0;
    lib::u64 frame_va  = 0;           // 它的 trap 帧（在 trap 栈顶之下）
    lib::u64 trap_stack_pa = 0;
    vm::Address_space as{};
};

/**
 * @brief 当前进程号。
 * @return 当前执行体绑定的 pid；没有绑定（引导早期）时返回 `No_pid`。
 */
[[nodiscard]] Pid current() noexcept;
/**
 * @brief 把一个执行体绑定到进程记录上。
 * @param[in] entity 执行体 id。
 * @param[in] pid    进程号。
 * @note 绑定写在 `tcb` 的用户数据格里：`tcb` 不知道那是 pid（依赖方向见文件头）。
 */
void bind(tcb::Id entity, Pid pid) noexcept;
/** @brief 当前绑定的执行体；未绑定或无记录返回 No_id。 */
[[nodiscard]] tcb::Id entity_of(Pid pid) noexcept;

/**
 * @brief 取一个进程的快照（按值）。
 * @param[in] pid 进程号。
 * @return 成功返回快照；pid 无效返回空 Optional。
 * @warning 快照接近 1 KiB：调用点如果要同时持有两份（返回值加局部量），
 *          很容易撞上 `-Wframe-larger-than=4096`。只想读一个字段时请用专用入口
 *          （如 `get_cwd`）。
 */
[[nodiscard]] lib::Optional<Snapshot> get(Pid pid) noexcept;
/// @brief 整体写回一个进程记录（"构造即冻结、整体替换"的更新方式）。
void update(Pid pid, Snapshot const& s) noexcept;

/** @brief 建立引导进程与三个独立终端 fd。成功消费 as、trap 栈，失败由调用方保留。 */
enum class Root_terminal { Standard, Controlling };
[[nodiscard]] Pid create_root(vm::Address_space as, lib::u64 entry, lib::u64 stack_top,
                              lib::u64 frame_va, lib::u64 trap_stack_pa,
                              cap::Space& caps, Root_terminal terminal = Root_terminal::Standard) noexcept;

enum class Group_error { None, No_process, Permission, After_exec };
// 查询和更改进程组前，由 syscall 层按目标进程能力授权。
[[nodiscard]] Pid group_of(Pid pid) noexcept;
[[nodiscard]] Group_error set_group(Pid asker, Pid target, Pid group) noexcept;
void note_exec(Pid pid) noexcept;

// 绑定仅来自 Controlling 引导。更换前台前由调用方验证终端 Foreground 能力。
[[nodiscard]] bool has_controlling_terminal(Pid pid) noexcept;
[[nodiscard]] Pid terminal_group() noexcept;
[[nodiscard]] bool set_terminal_group(Pid asker, Pid group) noexcept;
[[nodiscard]] bool terminal_can_read(Pid pid) noexcept;
void interrupt_terminal_group() noexcept;

/* ---- 继承：ADR-0012 的另一半（参见之）---- */

/** @brief 继承（C2 的途径 ①，参见 C2）：把父进程的能力空间复制给子进程。
 * 不要求 `Transfer` —— 若要求，`06` 给 init 的那些只有 `Duplicate` 的槽位
 * 就一个都传不下去，子进程的能力空间会是空的。 */
void inherit_caps(Pid parent, Pid child) noexcept;

/** @brief 铸子进程自己的那份自我能力（自送信号用）。必须在 inherit_caps 之后调用。 */
void mint_self_cap(Pid child) noexcept;

/** @brief 最近一次继承的统计量（诊断用，见 Space::Inherit_stat）。 */
cap::Space::Inherit_stat last_inherit_stat() noexcept;

/** @brief 最近一次继承复制了多少个槽位 —— 验收点：子进程拿到了父进程的能力。
 * （若继承错误地要求 `Transfer`，这里会是 0。） */
[[nodiscard]] lib::usize last_inherit_count() noexcept;

/** @brief 登记一个子进程（能力空间先空着，随后由 `inherit_caps` 填）。
 * @post 成功才消费 as 与 trap_stack_pa；返回 No_pid 时两者仍归调用方，且不残留临时记录。
 * @see ADR-0029
 */
[[nodiscard]] Pid create_child(Pid parent, vm::Address_space as, lib::u64 entry,
                               lib::u64 stack_top, lib::u64 frame_va,
                               lib::u64 trap_stack_pa) noexcept;

/// @brief 该进程是否还有子进程（收尸完的也算"有"，直到被回收）。
[[nodiscard]] bool has_children(Pid parent) noexcept;

/* 验收用：活槽位数与"是否持有某个对象的能力"。 */
/** @brief 该进程的能力空间。`cap` 不认识 pid（方向是 `proc` 指向 `cap`），
 * 所以由 `proc` 把它暴露出来 —— `syscall` 与 `ipc` 都要用它。 */
[[nodiscard]] cap::Space& space_of(Pid pid) noexcept;

/* ---- 信号（参见 V13 与 A1）---- */

/** @brief 把 `sig` 挂到 `pid` 的待决位上；越界或不可捕获的信号返回 false。 */
[[nodiscard]] bool raise_signal(Pid pid, lib::u32 sig) noexcept;

/** @brief 某个子进程的 `Cap<Process, Signal>` 槽位（`kill` 的授权依据）。
 * 非子进程，或没有该能力时：没有值。 */
[[nodiscard]] lib::Optional<lib::Slot_id> signal_cap_for_child(Pid parent, Pid child) noexcept;

/** @brief 自己那份 `Cap<Process, Signal>` 槽位（自送信号用）。 */
[[nodiscard]] lib::Optional<lib::Slot_id> self_signal_cap(Pid pid) noexcept;

/** @brief 按 pid 找一个子进程；找不到返回 `No_pid`。 */
[[nodiscard]] Pid find_child(Pid parent, Pid wanted) noexcept;

/** @brief `wait4` 的 `pid` 过滤（参见 F4；阻塞点来自 t8）。`wanted == No_pid`（或 0）
 * 表示"任意子进程"。
 * 旧接口没有 `wanted`，于是带 `a0=9999` 的等待会返回任意一个僵尸子进程的 pid
 * （参见 t8 的实测）。 */
[[nodiscard]] lib::Optional<Pid> find_zombie_child(Pid parent, Pid wanted = No_pid) noexcept;

//  ---- 当前工作目录（`chdir`）----
//
// 走专用入口而不是"取一份 `Snapshot` 再看 `cwd`"：`Snapshot` 现在有近 1 KiB
// （信号表 520 + 路径 256 + 地址空间 + 若干 id），按值取一份会直接顶到
// `-Wframe-larger-than=4096`，而调用点还常常要存两份（返回值 + 局部量）。
/**
 * @brief 取当前工作目录（写入缓冲区，总是 NUL 结尾）。
 * @param[in]  pid 进程号。
 * @param[out] out 目标缓冲。
 * @param[in]  cap 缓冲容量。
 * @return 路径是否完整放进了缓冲（放不下时截断并返回 false）。
 * @note 路径为未设置时按 `/` 读出。
 */
[[nodiscard]] bool get_cwd(Pid pid, char* out, lib::usize cap) noexcept;
/// @brief 设置当前工作目录（超长则截断）。
void set_cwd(Pid pid, const char* path) noexcept;
/// @brief 把工作目录从一个进程复制到另一个（`fork` 用）。
void copy_cwd(Pid from, Pid to) noexcept;

/** @brief 根目录能力的槽位（`openat`/`chdir` 的授权起点）。 */
[[nodiscard]] lib::Slot_id root_dir_cap_of(Pid pid) noexcept;

/** @brief 记下"被信号杀死"（`wait4` 要能报出来，参见 S5.3）。 */
void mark_signalled(Pid pid, lib::u32 sig) noexcept;
[[nodiscard]] lib::u64 exit_status_of(Pid pid) noexcept;

/* ---- 信号：投递与安装（参见 V13 与 A1）---- */

/** @brief 取出一个待决且未被阻塞的信号（编号小的先）；没有则返回 0。
 * 取出即投递 —— 同时清掉待决位。 */
/** @brief 不消费待决位；忽略信号和屏蔽信号不会中断等待。 */
[[nodiscard]] bool has_interrupting_signal(Pid pid) noexcept;
using Event_hook = void (*)(Pid);
/** @brief 一次注册；置待决位或退出后通知，不授予权利，不消费信号。 */
[[nodiscard]] bool register_event_hook(Event_hook hook) noexcept;
[[nodiscard]] lib::u32 take_pending(Pid pid) noexcept;

/** @brief 该信号的处理方式（用户地址 / `Sig_dfl` / `Sig_ign`）与内核侧 `sa_flags`。
 * 没有用户蹦床这一项：riscv64 的 musl 不传 `sa_restorer`，返回地址由内核给。 */
void handler_of(Pid pid, lib::u32 sig, lib::u64& out_handler, lib::u64& out_flags) noexcept;

/// @brief 安装信号处理方式（用户地址 / `Sig_dfl` / `Sig_ign`）与动作标志。
void set_handler(Pid pid, lib::u32 sig, lib::u64 handler, lib::u64 flags) noexcept;
/**
 * @brief 改写信号屏蔽字。
 * @param[in] set 要用的掩码。
 * @param[in] how `how == 0` 直接覆盖，非 0 时按屏蔽（阻塞）语义并入。
 */
void set_blocked(Pid pid, lib::u32 set, lib::u32 how) noexcept;
/// @brief 当前的信号屏蔽字（位下标即信号编号）。
[[nodiscard]] lib::u32 blocked_of(Pid pid) noexcept;


/// @brief 该进程能力空间里的活槽位数（验收与诊断用）。
[[nodiscard]] lib::usize live_slots(Pid pid) noexcept;
/// @brief 该进程是否持有指向 `object`（且种类为 `kind`）的能力。
[[nodiscard]] bool has_object(Pid pid, lib::u64 object, cap::Kind kind) noexcept;

/* ---- 地址空间 ---- */

/** @brief 逐页复制 `src` 的用户半边（内容也复制，不做 COW）。 */
[[nodiscard]] lib::Result<vm::Address_space, vm::Map_err>
copy_user_pages(vm::Address_space const& src) noexcept;

/** @brief 释放一个进程地址空间的用户半边所占的帧（叶帧 + `L1`/`L0` 中间表 + 根表）。
 *
 * ⚠️ 调用方必须保证 `as` 不是当前 `satp` —— 根表也会被归还。
 * 典型调用点：`reap`（僵尸进程）、`exec_into`（换掉的那个旧空间，先装新 `satp`）、
 * `abandon`（登记了但从未开始运行的进程）。 */
void free_user_pages(vm::Address_space& as) noexcept;

/* ---- 生命周期 ---- */

/**
 * @brief 标记为僵尸并记下退出码。
 * @param[in] pid  进程号。
 * @param[in] code 退出码（被信号杀死时用 `mark_signalled` 另记）。
 * @post 记录不再参与调度，但 pid 与退出状态一直保留到父进程收尸。
 */
void mark_zombie(Pid pid, lib::u64 code) noexcept;
/**
 * @brief 收尸：回收该进程的地址空间、trap 栈与记录。
 * @param[in] pid 进程号。
 * @pre   该进程已经不是当前进程（`free_user_pages` 会把根表也归还）。
 */
void reap(Pid pid) noexcept;

/** @brief 丢弃一个已登记但从未开始运行的进程（`sched::spawn` 失败时的收尾）：
 * 归还它的地址空间与 trap 栈、清掉进程记录，并把父进程空间里那份
 * `Cap<Process,…>` 也释放掉。不做这一步的话 pid 槽位、地址空间、trap 栈与
 * 父进程的能力槽会永久泄漏，而且 `has_children` 恒为真，于是父进程的等待调用
 * 永远等下去（等待语义参见 S5.3）。 */
void abandon(Pid pid) noexcept;

} // namespace kernel::proc

#endif
