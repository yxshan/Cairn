#include <kernel/arch/mem.hpp>
#include <kernel/lib/console.hpp>
#include <kernel/dev/console.hpp>
#include <kernel/arch/riscv64/pte.hpp>
#include <kernel/proc/proc.hpp>
#include <kernel/vm/elf.hpp>

/**
 * @brief 进程表：记录表、能力空间、fd 表、打开文件描述表、信号状态与收尾。
 *
 * @resp    分配与回收进程记录，持有每个进程的能力空间副本、fd 表与打开文件描述表，
 *          维护信号处理器与待决信号，并在进程结束时归还它占用的全部资源。
 * @nonresp 不决定调度（那是 sched 的事），不做路径解析与文件查找（那是 fs 的事）；
 *          不做授权判断本身 —— 它只回答「这个进程持有什么能力」。
 * @onfail  查不到进程时返回空 Optional 或 No_pid，不 panic；
 *          创建失败回 No_pid，由调用方翻译成错误码。
 *
 * @invariant fd 是能力的视图：fd 表里存的是本进程能力空间里的槽位号，
 *            所以继承能力时必须保下标，否则子进程继承来的 fd 会指到别的东西。
 * @invariant 控制台 fd 持有独立的字符设备能力。
 * @note 这个文件是本轮改动里最大的一处：它把「谁是谁」与「谁能做什么」都收在一处。
 * @see ADR-0012
 * @see ADR-0019
 */

namespace kernel::proc {

namespace {

using lib::usize;
using lib::u64;

struct Proc {
    Snapshot  snap{};             // 含 vm::Address_space
    cap::Space caps{};            // 每个进程一张能力表
    File_desc fds[Max_fds]{};     // 0/1/2 可以是真表项（重定向）；其余按需分配
    tcb::Id entity = tcb::No_id;
    Pid session = No_pid;
    Pid group = No_pid;
    bool execed = false;
    bool      used = false;
};

struct Terminal_binding {
    Pid session = No_pid;
    Pid group = No_pid;
};

//  单一命名的所有者：进程表只能经本文件的接口改动。
// 这个数组很大（每个进程一张能力表加两张表），因此必须活在命名空间作用域，
// 不能放在栈上。
constinit Proc g_procs[Max_procs]{};
constinit Pid       g_next_pid = 1;
constinit lib::usize g_last_inherit = 0;
cap::Space::Inherit_stat g_last_inherit_stat{};   // 最近一次继承复制了多少槽位

//  由 pid 取记录。pid 从 1 开始编号（0 表示「没有」），所以下标是 pid - 1；
// 除了范围还要查 used：未使用的槽位内容不可信。
[[nodiscard]] Proc* at(Pid pid) noexcept
{
    if (pid == No_pid || pid > Max_procs) { return nullptr; }
    auto& p = g_procs[pid - 1];
    return p.used ? &p : nullptr;
}

Event_hook& event_hook() noexcept { static Event_hook hook = nullptr; return hook; }

Terminal_binding& terminal_binding() noexcept
{
    static Terminal_binding binding{};
    return binding;
}

bool group_exists(Pid session, Pid group, bool live_only = false) noexcept
{
    if (group == No_pid) { return false; }
    for (const auto& p : g_procs) {
        if (p.used && p.session == session && p.group == group
            && (!live_only || p.snap.state == State::Live)) { return true; }
    }
    return false;
}

void clear_empty_foreground() noexcept
{
    auto& binding = terminal_binding();
    if (!group_exists(binding.session, binding.group)) { binding.group = No_pid; }
}

bool pid_reserved(Pid id) noexcept
{
    // 组长或会话首进程退出后，仍被引用的编号不能标记另一个进程。
    for (const auto& p : g_procs) {
        if (p.used && (p.group == id || p.session == id || p.snap.parent == id)) { return true; }
    }
    return false;
}

} // namespace

Pid current() noexcept
{
    // pid 存在执行体的那一格「调用方自己解释的数据」里：tcb 不必认识进程。
    return static_cast<Pid>(tcb::user_data(tcb::current()));
}

void bind(tcb::Id entity, Pid pid) noexcept
{
    auto* p = at(pid);
    if (p == nullptr) { return; }
    p->entity = entity;
    tcb::set_user_data(entity, pid);
}

tcb::Id entity_of(Pid pid) noexcept
{
    const auto* p = at(pid);
    return p == nullptr ? tcb::No_id : p->entity;
}

lib::Optional<Snapshot> get(Pid pid) noexcept
{
    const auto* p = at(pid);
    if (p == nullptr) { return lib::Optional<Snapshot>{}; }
    return lib::Optional<Snapshot>{ p->snap };
}

void update(Pid pid, Snapshot const& s) noexcept
{
    auto* p = at(pid);
    if (p != nullptr) { p->snap = s; }
}

namespace {

Pid create_common(Pid parent, vm::Address_space as, u64 entry, u64 stack_top, u64 frame_va,
                  u64 trap_stack_pa, cap::Space* seed) noexcept
{
    for (usize i = 0; i < Max_procs; ++i) {
        const auto id = static_cast<Pid>(i + 1);
        if (g_procs[i].used || pid_reserved(id)) { continue; }

        g_procs[i].used = true;
        g_procs[i].entity = tcb::No_id;
        // 有种子能力空间就整份拷过来（引导起的第一个进程走这条路）。
        if (seed != nullptr) { g_procs[i].caps = *seed; }

        g_procs[i].snap = Snapshot{};
        g_procs[i].snap.pid = id;
        g_procs[i].session = id;
        g_procs[i].group = id;
        g_procs[i].execed = false;
        g_procs[i].snap.parent = parent;
        g_procs[i].snap.state = State::Live;
        g_procs[i].snap.entry = entry;
        g_procs[i].snap.stack_top = stack_top;
        g_procs[i].snap.frame_va = frame_va;
        g_procs[i].snap.trap_stack_pa = trap_stack_pa;
        g_procs[i].snap.as = as;

        // 下一个 pid 预置成「本下标加二」：pid 从 1 开始，所以下一个是 i + 2。
        g_next_pid = static_cast<Pid>(i + 2);
        const Pid me = g_procs[i].snap.pid;

        //  给自己铸造一份「对本进程的信号 / 等待」能力 ——
        // 自送信号（raise）与将来 wait 自己的子进程都要用它（`Cap<Process, Signal|Wait>`）。
        // 铸造即持有（本内核没有环境权限，能力只能被铸造出来）。
        // 注意铸的是本进程自己的能力空间而不是传入的种子空间：
        // caps 是上面从种子拷过来的，往种子里铸的话这份拷贝永远看不到它，
        // self_signal_cap 就会给出一个在本进程空间里空着的槽位，
        // 于是 tkill(self, sig) 与 raise() 一律回 -EPERM。
        if (seed != nullptr) {
            const auto self =
                g_procs[i].caps.create<Process_obj, lib::GAll, Process_obj::full()>(me);
            if (self.has_value()) { g_procs[i].snap.self_cap = self.value().id(); }
        }
        return me;
    }

    return No_pid;
}

} // namespace

Pid create_child(Pid parent, vm::Address_space as, u64 entry, u64 stack_top, u64 frame_va,
                 u64 trap_stack_pa) noexcept
{
    //  子进程的能力空间先空着（随后由 inherit_caps 填），所以这里传空指针。
    // 先填再拷是刻意的顺序：继承要求两头都是干净的镜像。
    // 登记成功之前资源仍归调用方；临时记录不可拥有它们，否则失败时会清理两遍。
    const Pid child = create_common(parent, vm::Address_space{}, entry, stack_top, frame_va, 0, nullptr);
    if (child == No_pid) { return No_pid; }

    auto* chi = at(child);

    //  父进程对子进程的能力 —— 终止（`kill`）与等待（`wait4`）的授权依据
    // （原文就是这条规则，参见 S5.3 第 647 行）。
    // 铸进父进程的空间里，但把槽位号记在子进程的记录上：
    // 于是「谁是父」这件事由子进程一侧也能看出来。
    auto* par = at(parent);
    if (par == nullptr || chi == nullptr) { abandon(child); return No_pid; }

    constexpr Process_obj::Spec child_control{ Process_obj::only(Process_obj::R::Signal).mask
                                               | Process_obj::only(Process_obj::R::Wait).mask };
    const auto c = par->caps.create<Process_obj, lib::GAll, child_control>(child);
    if (!c.has_value()) {
        /*  铸不出来就不能留下这个子进程：没有这份能力，父进程既等不了它也终止不了它
         *  —— 那种孩子会一直占着进程表项与地址空间，而调用方还以为 fork 成功了。
         *  先把 parent_cap 置成越界哨兵再回收，否则 abandon 会去释放一个从未分配过的槽位。 */
        chi->snap.parent_cap = lib::Slot_id{ static_cast<lib::u32>(cap::Slot_count), 0 };
        abandon(child);
        return No_pid;
    }
    chi->snap.parent_cap = c.value().id();
    chi->session = par->session;
    chi->group = par->group;
    chi->snap.as = as;
    chi->snap.trap_stack_pa = trap_stack_pa;
    return child;
}

void mint_self_cap(Pid child) noexcept
{
    auto* chi = at(child);
    if (chi == nullptr) { return; }
    //  必须在继承之后铸：子进程的能力空间是父进程的镜像（下标与代数逐字相同），
    // 提前铸会占掉父进程也要用的下标，把继承挤掉一项 ——
    // 症状是继承过去的 fd 少一个，而不是报错。
    const auto self = chi->caps.create<Process_obj, lib::GAll, Process_obj::full()>(child);
    if (self.has_value()) { chi->snap.self_cap = self.value().id(); }
}

/* ---- 当前工作目录 ---- */

bool get_cwd(Pid pid, char* out, lib::usize cap) noexcept
{
    if (out == nullptr || cap < 2) { return false; }
    const auto* p = at(pid);
    //  没设过就回根目录：新进程不在四个创建路径上逐个初始化，
    // 逐个初始化是「少一处漏一处」的写法，所以这里给一个确定的默认值。
    if (p == nullptr || p->snap.cwd[0] != '/') { out[0] = '/'; out[1] = 0; return true; }
    lib::usize n = 0;
    // 留一格给结尾 NUL：n + 1 < cap 是这个意思。
    while (p->snap.cwd[n] != 0 && n + 1 < cap) { out[n] = p->snap.cwd[n]; ++n; }
    out[n] = 0;
    return true;
}

void set_cwd(Pid pid, const char* path) noexcept
{
    auto* p = at(pid);
    if (p == nullptr || path == nullptr) { return; }
    // 超长时截断而不是拒绝：cwd 只影响相对路径解析，不值得让调用失败。
    lib::usize n = 0;
    while (path[n] != 0 && n + 1 < Max_cwd) { p->snap.cwd[n] = path[n]; ++n; }
    p->snap.cwd[n] = 0;
}

void copy_cwd(Pid from, Pid to) noexcept
{
    auto* f = at(from);
    auto* t = at(to);
    if (f == nullptr || t == nullptr) { return; }
    // 逐字节拷到 NUL 为止，最后再兜一个 NUL：源串若恰好占满长度，目标仍以 NUL 结尾。
    for (lib::usize i = 0; i < Max_cwd; ++i) {
        t->snap.cwd[i] = f->snap.cwd[i];
        if (f->snap.cwd[i] == 0) { break; }
    }
    t->snap.cwd[Max_cwd - 1] = 0;
}

lib::Slot_id root_dir_cap_of(Pid pid) noexcept
{
    const auto* p = at(pid);
    return p == nullptr ? lib::Slot_id{} : p->snap.root_dir_cap;
}

bool has_children(Pid parent) noexcept
{
    for (usize i = 0; i < Max_procs; ++i) {
        if (g_procs[i].used && g_procs[i].snap.parent == parent) { return true; }
    }
    return false;
}

namespace {
template <dev::Console::Spec rights>
bool grant_console(Proc& p, usize fd) noexcept
{
    const auto grant = p.caps.create<dev::Console, lib::GNone, rights>(dev::Console_object);
    if (!grant.has_value()) { return false; }
    File_desc entry{};
    entry.used = true;
    entry.kind = Fd_kind_console;
    entry.object = dev::Console_object;
    entry.cap = grant.value().id();
    p.fds[fd] = entry;
    return true;
}

bool seed_stdio(Proc& p, Root_terminal terminal) noexcept
{
    constexpr auto read = dev::Console::only(dev::Console::R::Read);
    constexpr auto write = dev::Console::only(dev::Console::R::Write);
    constexpr auto foreground = dev::Console::only(dev::Console::R::Foreground);
    constexpr dev::Console::Spec controller{static_cast<lib::u16>(write.mask | foreground.mask)};
    if (!grant_console<read>(p, 0) || !grant_console<write>(p, 1)) { return false; }
    return terminal == Root_terminal::Controlling ? grant_console<controller>(p, 2)
                                                 : grant_console<write>(p, 2);
}
} // namespace

Pid create_root(vm::Address_space as, u64 entry, u64 stack_top, u64 frame_va, u64 trap_stack_pa,
                cap::Space& caps, Root_terminal terminal) noexcept
{
    auto& binding = terminal_binding();
    if (terminal == Root_terminal::Controlling && binding.session != No_pid) { return No_pid; }
    const Pid pid = create_common(No_pid, vm::Address_space{}, entry, stack_top, frame_va, 0, &caps);
    auto* p = at(pid);
    if (p == nullptr) { return No_pid; }
    if (!seed_stdio(*p, terminal)) {
        abandon(pid);
        return No_pid;
    }
    p->snap.as = as;
    p->snap.trap_stack_pa = trap_stack_pa;
    if (terminal == Root_terminal::Controlling) { binding = {pid, pid}; }
    return pid;
}

Pid group_of(Pid pid) noexcept
{
    const auto* p = at(pid);
    return p == nullptr ? No_pid : p->group;
}

Group_error set_group(Pid asker, Pid target, Pid group) noexcept
{
    const auto* owner = at(asker);
    auto* p = at(target);
    if (owner == nullptr || p == nullptr || p->snap.state != State::Live) { return Group_error::No_process; }
    if (owner->session != p->session) { return Group_error::Permission; }
    if (asker != target && p->execed) { return Group_error::After_exec; }
    if (p->group == group) { return Group_error::None; }
    if (p->session == target || (group != target && !group_exists(p->session, group))) {
        return Group_error::Permission;
    }
    p->group = group;
    clear_empty_foreground();
    return Group_error::None;
}

void note_exec(Pid pid) noexcept
{
    auto* p = at(pid);
    if (p != nullptr) { p->execed = true; }
}

bool has_controlling_terminal(Pid pid) noexcept
{
    const auto* p = at(pid);
    return p != nullptr && p->session == terminal_binding().session;
}

Pid terminal_group() noexcept { return terminal_binding().group; }

bool set_terminal_group(Pid asker, Pid group) noexcept
{
    auto& binding = terminal_binding();
    if (!has_controlling_terminal(asker) || !group_exists(binding.session, group, true)) { return false; }
    binding.group = group;
    return true;
}

bool terminal_can_read(Pid pid) noexcept
{
    const auto& binding = terminal_binding();
    return binding.session == No_pid || (has_controlling_terminal(pid) && group_of(pid) == binding.group);
}

void interrupt_terminal_group() noexcept
{
    const auto& binding = terminal_binding();
    if (binding.group == No_pid) { return; }
    for (const auto& p : g_procs) {
        if (p.used && p.snap.state == State::Live && p.session == binding.session && p.group == binding.group) {
            (void)raise_signal(p.snap.pid, 2); // SIGINT 来自终端，由组范围限定。
        }
    }
}

//  继承在这里兑现：继承（跨主语途之一）不要求 Transfer 权利。
// 若在这里要求 Transfer，子进程的能力空间会是空的 ——
// 给 init 的槽位只有复制权利而没有传递权利，整条用户路径会断在「子进程什么都做不了」。
void inherit_caps(Pid parent, Pid child) noexcept
{
    auto* par = at(parent);
    auto* chi = at(child);
    if (par == nullptr || chi == nullptr) { return; }
    // 先记下继承前的数量，才能算出这次到底搬过来几个槽位（诊断用）。
    const auto before = chi->caps.live_count();
    g_last_inherit_stat = par->caps.inherit_into(chi->caps);
    g_last_inherit = chi->caps.live_count() - before;

    //  根目录能力是继承来的，不是每进程新铸的：继承把槽位下标与代数逐字镜像过去，
    // 所以父进程那个 Slot_id 在子进程里同样有效，把这个编号抄给子进程即可。
    // 漏了这一步的症状是「父进程能建文件、所有子进程一律 EACCES」——
    // 而 shell 的重定向恰好全都发生在子进程里。
    // 条件用 copied > 0：一个槽位都没搬过来时，抄这个编号只会指到空槽位。
    if (g_last_inherit_stat.copied > 0) { chi->snap.root_dir_cap = par->snap.root_dir_cap; }
}

cap::Space::Inherit_stat last_inherit_stat() noexcept { return g_last_inherit_stat; }

lib::usize last_inherit_count() noexcept { return g_last_inherit; }

lib::Optional<File_desc> fd_get(Pid pid, lib::u64 fd) noexcept
{
    auto* p = at(pid);
    if (p == nullptr || fd >= Max_fds) { return lib::Optional<File_desc>{}; }
    return lib::Optional<File_desc>{ p->fds[fd] };
}

void fd_set(Pid pid, lib::u64 fd, File_desc d) noexcept
{
    auto* p = at(pid);
    if (p == nullptr || fd >= Max_fds) { return; }
    const auto old = p->fds[fd];
    if (d.used && d.ofd != 0) { ofd_retain(d.ofd); }
    p->fds[fd] = d;
    if (old.used && old.ofd != 0) { ofd_release(old.ofd); }
}

//  取下一个「已到达且未被阻塞」的信号。
// 先按阻塞掩码筛一遍再挑最小号：挑号顺序必须确定，
// 否则同一次投递在不同运行里可能先处理不同的信号。
lib::u32 take_pending(Pid pid) noexcept
{
    auto* p = at(pid);
    if (p == nullptr) { return 0; }
    const lib::u32 ready = p->snap.sig.pending & ~p->snap.sig.blocked;
    // 从 1 开始：0 表示「没有信号」。
    for (lib::u32 s = 1; s < Nsig; ++s) {
        if ((ready & (1u << s)) != 0) {
            // 取走即清位：不清的话同一个信号会被反复投递。
            p->snap.sig.pending &= ~(1u << s);
            return s;
        }
    }
    return 0;
}

//  查出某个信号的处理器与标志。先给默认值再覆盖：
// 参数非法或信号号越界时调用方拿到的是「默认动作」，而不是未初始化的输出。
void handler_of(Pid pid, lib::u32 sig, lib::u64& out_handler, lib::u64& out_flags) noexcept
{
    out_handler = Sig_dfl;
    out_flags = 0;
    auto* p = at(pid);
    if (p == nullptr || sig == 0 || sig >= Nsig) { return; }
    out_handler = p->snap.sig.handler[sig];
    out_flags   = p->snap.sig.flags[sig];
}

void set_handler(Pid pid, lib::u32 sig, lib::u64 handler, lib::u64 flags) noexcept
{
    auto* p = at(pid);
    //  不可捕获的信号（SIGKILL / SIGSTOP）必须挡在这里：
    // 允许覆盖它们的处理器等于让用户态取消掉内核的强制手段。
    if (p == nullptr || sig == 0 || sig >= Nsig || sig_uncatchable(sig)) { return; }
    p->snap.sig.handler[sig] = handler;
    p->snap.sig.flags[sig]   = flags;
}

void set_blocked(Pid pid, lib::u32 set, lib::u32 how) noexcept
{
    auto* p = at(pid);
    if (p == nullptr) { return; }
    if (how == 0)      { p->snap.sig.blocked |= set; }       // SIG_BLOCK
    else if (how == 1) { p->snap.sig.blocked &= ~set; }      // SIG_UNBLOCK
    else               { p->snap.sig.blocked = set; }        // SIG_SETMASK

    //  SIGKILL 与 SIGSTOP 不可阻塞（Linux 语义）。
    // 这一句必须放在三种模式之后：否则 SIG_SETMASK 一调用就能把它们挡住。
    p->snap.sig.blocked &= ~((1u << 9) | (1u << 19));
}

lib::u32 blocked_of(Pid pid) noexcept
{
    const auto* p = at(pid);
    return p == nullptr ? 0 : p->snap.sig.blocked;
}

bool register_event_hook(Event_hook hook) noexcept
{
    if (hook == nullptr || event_hook() != nullptr) { return false; }
    event_hook() = hook;
    return true;
}

bool has_interrupting_signal(Pid pid) noexcept
{
    const auto* p = at(pid);
    if (p == nullptr || p->snap.state != State::Live) { return false; }
    const auto ready = p->snap.sig.pending & ~p->snap.sig.blocked;
    for (lib::u32 sig = 1; sig < Nsig; ++sig) {
        if ((ready & (1u << sig)) == 0) { continue; }
        const auto handler = p->snap.sig.handler[sig];
        if (handler != Sig_ign && (handler != Sig_dfl || sig_default_terminates(sig))) {
            return true;
        }
    }
    return false;
}

bool raise_signal(Pid pid, lib::u32 sig) noexcept
{
    auto* p = at(pid);
    if (p == nullptr || sig == 0 || sig >= Nsig) { return false; }
    p->snap.sig.pending |= (1u << sig);
    if (event_hook() != nullptr) { event_hook()(pid); }
    return true;
}

//  找父进程留在子进程记录上的那份「对子进程的信号权」。
// 三重检查都必要：子进程存在、确实记的是这个父、槽位号落在能力表范围内。
lib::Optional<lib::Slot_id> signal_cap_for_child(Pid parent, Pid child) noexcept
{
    auto* chi = at(child);
    if (chi == nullptr) { return lib::Optional<lib::Slot_id>{}; }
    if (chi->snap.parent != parent) { return lib::Optional<lib::Slot_id>{}; }
    if (chi->snap.parent_cap.index >= cap::Slot_count) { return lib::Optional<lib::Slot_id>{}; }
    return lib::Optional<lib::Slot_id>{ chi->snap.parent_cap };
}

//  找本进程「对自己」的信号权（raise 与 tkill(self) 走它）。
// 槽位号越界就当作「没有」：那说明这个进程从没铸出过自权。
lib::Optional<lib::Slot_id> self_signal_cap(Pid pid) noexcept
{
    auto* p = at(pid);
    if (p == nullptr || p->snap.self_cap.index >= cap::Slot_count) {
        return lib::Optional<lib::Slot_id>{};
    }
    return lib::Optional<lib::Slot_id>{ p->snap.self_cap };
}

Pid find_child(Pid parent, Pid wanted) noexcept
{
    // 只认「这个父」名下的进程：否则一个进程能等到别人的孩子。
    for (usize i = 0; i < Max_procs; ++i) {
        const auto& p = g_procs[i];
        if (p.used && p.snap.parent == parent && p.snap.pid == wanted) { return wanted; }
    }
    return No_pid;
}

void mark_signalled(Pid pid, lib::u32 sig) noexcept
{
    auto* p = at(pid);
    if (p == nullptr) { return; }
    //  被信号打死也是「退出」：状态必须是僵尸，否则 wait 永远等不到它，
    // 而退出码按约定记 0（真正的死因在 killed_by 里，见下面的状态组装）。
    p->snap.state = State::Zombie;
    p->snap.killed_by = sig;
    p->snap.exit_code = 0;
    if (event_hook() != nullptr) { event_hook()(pid); }
}

lib::u64 exit_status_of(Pid pid) noexcept
{
    const auto* p = at(pid);
    if (p == nullptr) { return 0; }
    //  组装 POSIX 的 wait 状态字：被信号杀死则低 7 位是信号号；
    // 正常退出则退出码在 8..15 位。两种形态互斥，靠 killed_by 是否为 0 区分。
    return p->snap.killed_by != 0 ? static_cast<lib::u64>(p->snap.killed_by & 0x7F)
                                  : (p->snap.exit_code << 8);
}

cap::Space& space_of(Pid pid) noexcept
{
    auto* p = at(pid);
    //  没有这个进程时返回一个空的空间（不是野引用）—— 调用方对它的可用性判定
    // 一律为假，于是「权限不足」自然地成为结果，调用方不必先判进程是否存在。
    static cap::Space g_empty{};
    return p != nullptr ? p->caps : g_empty;
}

lib::usize live_slots(Pid pid) noexcept
{
    const auto* p = at(pid);
    return p != nullptr ? p->caps.live_count() : 0;
}

bool has_object(Pid pid, u64 object, cap::Kind kind) noexcept
{
    const auto* p = at(pid);
    // 进程不存在就算没有：调用方大多用它做「要不要回滚」的判断，保守为佳。
    return p != nullptr && p->caps.has_object(object, kind);
}

/*  复制用户页的失败出口：把已经建好的那部分地址空间还掉，再返回错误。
 *  两处失败（分不到帧、映射失败）共用它。不还的话每次失败都永久吃掉
 *  一片帧（根表、中间表、已复制的页都没人接手）。 */
[[nodiscard]] lib::Result<vm::Address_space, vm::Map_err>
map_fail(vm::Address_space& out, vm::Map_err e) noexcept
{
    free_user_pages(out);
    return lib::Result<vm::Address_space, vm::Map_err>{ lib::unexpected(e) };
}

lib::Result<vm::Address_space, vm::Map_err>
copy_user_pages(vm::Address_space const& src) noexcept
{
    auto fresh = vm::create_user_address_space();   // 非 const：下面要用它的可变引用      // 新根表 + 克隆内核半张
    if (!fresh.has_value()) {
        return lib::Result<vm::Address_space, vm::Map_err>{ lib::unexpected(fresh.error()) };
    }
    vm::Address_space out = fresh.value();

    //  遍历页表，不要遍历地址（与 free_user_pages 同一条纪律）。
    //
    // 旧实现按 4 KiB 步长走满用户地址上限（256 GiB），那是约 6700 万次 `pte_at` 查表，
    // 而绝大多数地址根本没有映射。真实代价是根表的那 256 项加实际存在的中间表，
    // 大约两千次。给 busybox sleep 1 做墙钟判据时量到了这个代价
    // （一次 fork 要好几秒的墙上时间），于是按同一条纪律改掉。
    const u64 user_vpn2 = vm::USER_LIMIT >> 30;
    for (u64 vpn2 = 0; vpn2 < user_vpn2; ++vpn2) {
        const u64 l1 = arch::pte_load(src.root.raw, vpn2);
        if (!arch::pte_is_valid(l1) || arch::pte_is_leaf(l1)) { continue; }   // 内核半张不复制
        const u64 l1_pa = arch::pte_pa(l1);
        for (u64 vpn1 = 0; vpn1 < arch::Pte_per_table; ++vpn1) {
            const u64 l0 = arch::pte_load(l1_pa, vpn1);
            if (!arch::pte_is_valid(l0) || arch::pte_is_leaf(l0)) { continue; }
            const u64 l0_pa = arch::pte_pa(l0);
            for (u64 vpn0 = 0; vpn0 < arch::Pte_per_table; ++vpn0) {
                const u64 pte = arch::pte_load(l0_pa, vpn0);
                if (!arch::pte_is_valid(pte) || !arch::pte_is_leaf(pte)) { continue; }
                // 只复制用户页：内核那半张是共享的，复制过去就多了一份别名。
                if (!arch::pte_is_user(pte)) { continue; }
                // 从三段下标拼回虚拟地址：镜像两侧的下标逐个对应，地址必须一致。
                const u64 va = (vpn2 << 30) | (vpn1 << 21) | (vpn0 << 12);

                const auto nf = vm::alloc_frame();
                if (!nf.has_value()) { return map_fail(out, vm::Map_err::No_frame); }
                // 先拷内容再映射：映射成功之后这一帧就归子进程的空间管了。
                arch::copy_page_pa(nf.value().raw, arch::pte_pa(pte));

                // 权限逐位照抄父进程：复制不能把只读页变成可写页。
                const vm::Map_flags mf{ (pte & arch::PteRead) != 0,
                                        arch::pte_is_writable(pte),
                                        arch::pte_is_executable(pte),
                                        arch::pte_is_user(pte) };
                const auto m = vm::map(out, va, nf.value(), mf);
                if (!m.has_value()) {
                    vm::free_frame(nf.value());                  // 映射失败先还这一帧
                    return map_fail(out, m.error());
                }
            }
        }
    }

    //  分配状态也要跟着走（子进程的 brk 从父进程那里接着长）。
    // 只拷页表不拷这两个游标，子进程一分配就会覆盖父进程已经用过的地址。
    out.brk = src.brk;
    out.mmap_top = src.mmap_top;
    return lib::Result<vm::Address_space, vm::Map_err>{ out };
}

//  回收整张用户地址空间：叶帧 + 页表帧 + 根表帧。
//
// 只回收叶是不够的：每次创建进程都会新建 1 张根表 + 1 个 L1 + 1 个 L0，
// 漏掉它们就是每个进程永久泄漏 3 帧（帧池前沿被顶高，下一个进程的 trap 栈地址跟着漂）。
// 调用约束见头文件：as 不能是当前 satp 指向的那一张。
void free_user_pages(vm::Address_space& as) noexcept
{
    const u64 root = as.root.raw;
    if (root == 0) { return; }

    //  遍历页表，不要遍历地址（同一条纪律）。
    // 原先按 4 KiB 步长走满用户地址上限，每次收尾要 6400 万次 `pte_at` 查表；
    // 改成走表后只访问实际存在的中间表，
    // 而且叶帧回收与中间表回收合成同一次遍历。
    //
    // 只走下半天（用户窗口）：上半天那几百项是从引导根表整段搬过来的
    // 共享内核页表 —— 动它们等于把内核自己的映射还进帧池。
    const u64 user_vpn2 = vm::USER_LIMIT >> 30;
    for (u64 vpn2 = 0; vpn2 < user_vpn2; ++vpn2) {
        const u64 l1 = arch::pte_load(root, vpn2);
        if (!arch::pte_is_valid(l1) || arch::pte_is_leaf(l1)) { continue; }
        const u64 l1_pa = arch::pte_pa(l1);

        for (u64 vpn1 = 0; vpn1 < arch::Pte_per_table; ++vpn1) {
            const u64 l0 = arch::pte_load(l1_pa, vpn1);
            if (!arch::pte_is_valid(l0) || arch::pte_is_leaf(l0)) { continue; }
            const u64 l0_pa = arch::pte_pa(l0);

            //  先把这张 L0 里的叶帧还掉，再还表本身。
            // 顺序不能反：表先还掉的话，那些叶帧的物理地址就再也找不回来了。
            for (u64 vpn0 = 0; vpn0 < arch::Pte_per_table; ++vpn0) {
                const u64 pte = arch::pte_load(l0_pa, vpn0);
                if (!arch::pte_is_valid(pte) || !arch::pte_is_leaf(pte)) { continue; }
                // 先清表项再还帧：否则这个期间表里留着一个指向已归还帧的悬挂项。
                arch::pte_store(l0_pa, vpn0, 0);
                const u64 pa = arch::pte_pa(pte);
                if (pa != 0) { vm::free_frame(vm::Phys_addr{ pa }); }
            }
            vm::free_frame(vm::Phys_addr{ l0_pa });
        }
        vm::free_frame(vm::Phys_addr{ l1_pa });
    }
    vm::free_frame(vm::Phys_addr{ root });

    //  置 0 之后，任何对这个空间的误用都会走「没有根表」的错误路径，
    // 而不是悄悄遍历已经归还的帧。
    as.root = vm::Phys_addr{ 0 };
}

namespace {

//  释放一个进程占用的全部资源并清掉它的记录（地址空间 + trap 栈 + 能力 + fd）。
// reap（僵尸）与 abandon（未运行）共用同一条收尾路径 ——
// 两处各写一遍必然有一处漏掉某类资源。
void release_process(Proc& p) noexcept
{
    // 顺序：先还内存，再清表。反过来的话清完表就找不到那些帧了。
    free_user_pages(p.snap.as);
    if (p.snap.trap_stack_pa != 0) {
        vm::free_frame_run(vm::Phys_addr{ p.snap.trap_stack_pa }, Trap_stack_pages);
    }
    auto& binding = terminal_binding();
    if (p.snap.pid == binding.session) { binding = {}; }
    p.snap = Snapshot{};
    p.caps.clear();          // 原地清空（不能整体赋值，栈上装不下那份临时对象）
    for (auto& fd : p.fds) {
        if (fd.used && fd.ofd != 0) { ofd_release(fd.ofd); }
        fd = File_desc{};
    }
    // used 最后清：它一旦为假，这个槽位就允许被下一个进程复用了。
    p.used = false;
    clear_empty_foreground();
}

} // namespace

void mark_zombie(Pid pid, u64 code) noexcept
{
    auto* p = at(pid);
    if (p == nullptr) { return; }
    p->snap.state = State::Zombie;
    p->snap.exit_code = code;
    if (event_hook() != nullptr) { event_hook()(pid); }
}

lib::Optional<Pid> find_zombie_child(Pid parent, Pid wanted) noexcept
{
    for (usize i = 0; i < Max_procs; ++i) {
        const auto& p = g_procs[i];
        if (!p.used || p.snap.parent != parent || p.snap.state != State::Zombie) { continue; }
        //  指定了 pid 就只认它（`wait4(9999)` 不该返回别的孩子，参见 F4）：
        // 不带匹配（等任意孩子）时才回退到「第一个僵尸」。
        // 不这么做的话，等一个特定 pid 会返回别的孩子，调用方拿到的状态就错了。
        if (wanted != No_pid && p.snap.pid != wanted) { continue; }
        return lib::Optional<Pid>{ p.snap.pid };
    }
    return lib::Optional<Pid>{};
}

void reap(Pid pid) noexcept
{
    auto* p = at(pid);
    // 只收僵尸：收一个还活着的进程等于把它的内存从脚下抽走。
    if (p == nullptr || p->snap.state != State::Zombie) { return; }

    //  与 abandon 同一套收尾：先把父进程与那份能力的编号取出来，再释放记录
    //（释放会清空快照，之后再也找不到这两个值）。
    //  正常回收路径也必须还这个槽。不还的话，每 fork 出一个子进程再 wait 掉，
    // 父进程就少一个能力槽；攒够槽位上限之后父进程再也建不了子进程。
    const Pid parent = p->snap.parent;
    const lib::Slot_id pc = p->snap.parent_cap;
    release_process(*p);

    auto* par = at(parent);
    if (par != nullptr && pc.index < cap::Slot_count) { (void)par->caps.release(pc); }
}

void abandon(Pid pid) noexcept
{
    auto* p = at(pid);
    //  只丢还没跑起来的那种（活着且从未与执行体绑定）。
    // 已经跑过的进程走「标记僵尸再回收」，因为它的栈与地址空间可能还在被引用。
    if (p == nullptr || p->snap.state != State::Live) { return; }

    //  先把这两项取出来再释放记录：释放会把快照清空，
    // 那时就再也找不到父进程与那份能力的编号了。
    const Pid parent = p->snap.parent;
    const lib::Slot_id pc = p->snap.parent_cap;
    release_process(*p);

    //  父进程空间里那份「对子进程的权限」（`Cap<Process,…>`，用来终止与等待子进程的）
    // 也要还 ——
    // 不还的话每失败一次创建就吃掉父进程一个能力槽。
    auto* par = at(parent);
    if (par != nullptr && pc.index < cap::Slot_count) { (void)par->caps.release(pc); }
}

} // namespace kernel::proc
