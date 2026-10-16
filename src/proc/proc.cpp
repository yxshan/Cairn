#include <kernel/arch/mem.hpp>
#include <kernel/lib/console.hpp>
#include <kernel/arch/riscv64/pte.hpp>
#include <kernel/proc/proc.hpp>
#include <kernel/vm/elf.hpp>

namespace kernel::proc {

namespace {

using lib::usize;
using lib::u64;

struct Proc {
    Snapshot  snap{};             // 含 `vm::Address_space`
    cap::Space caps{};            // ★ **每个进程一张能力表**
    File_desc fds[Max_fds]{};     // 0/1/2 可以是真表项（重定向）；其余按需分配
    Ofd       ofds[Max_ofds]{};   // ★ F3：打开文件描述（`dup` 共享偏移的宿主）
    bool      used = false;
};

/* F4 的单一命名的所有者 */
constinit Proc g_procs[Max_procs]{};
constinit Pid       g_next_pid = 1;
constinit lib::usize g_last_inherit = 0;
cap::Space::Inherit_stat g_last_inherit_stat{};   // 最近一次继承复制了多少槽位

[[nodiscard]] Proc* at(Pid pid) noexcept
{
    if (pid == No_pid || pid > Max_procs) { return nullptr; }
    auto& p = g_procs[pid - 1];
    return p.used ? &p : nullptr;
}

} // namespace

Pid current() noexcept
{
    return static_cast<Pid>(tcb::user_data(tcb::current()));
}

void bind(tcb::Id entity, Pid pid) noexcept { tcb::set_user_data(entity, pid); }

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
        if (g_procs[i].used) { continue; }

        g_procs[i].used = true;
        if (seed != nullptr) { g_procs[i].caps = *seed; }

        g_procs[i].snap = Snapshot{};
        g_procs[i].snap.pid = static_cast<Pid>(i + 1);
        g_procs[i].snap.parent = parent;
        g_procs[i].snap.state = State::Live;
        g_procs[i].snap.entry = entry;
        g_procs[i].snap.stack_top = stack_top;
        g_procs[i].snap.frame_va = frame_va;
        g_procs[i].snap.trap_stack_pa = trap_stack_pa;
        g_procs[i].snap.as = as;

        g_next_pid = static_cast<Pid>(i + 2);
        const Pid me = g_procs[i].snap.pid;

        /* 给自己铸造一份 `Cap<Process, Signal|Wait>` ——
         * 自送信号（`raise`）与将来 `wait` 自己的子进程都要用它。
         * **铸造即持有**（C1：没有环境权限，能力只能被铸造出来）。 */
        /* 注意铸的是 `g_procs[i].caps` 而不是 `*seed`：`caps` 是在上面那一行
         * 从种子空间拷过来的，往种子里铸的话这份拷贝永远看不到它 
         * `self_signal_cap` 给出一个在本进程空间里空着的槽位 
         * `tkill(self, sig)` / `raise()` 一律回 -EPERM。 */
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
    /* 子进程的能力空间先空着（随后由 `inherit_caps` 填），所以这里传 nullptr */
    const Pid child = create_common(parent, as, entry, stack_top, frame_va, trap_stack_pa, nullptr);
    if (child == No_pid) { return No_pid; }

    auto* chi = at(child);

    /* 父进程对子进程的能力 —— kill / wait4 的授权依据（S5.3 第 647 行）。
     * 铸进父进程的空间里，槽位记在子进程的记录上。 */
    auto* par = at(parent);
    if (par != nullptr && chi != nullptr) {
        const auto c = par->caps.create<Process_obj, lib::GAll, Process_obj::full()>(child);
        if (c.has_value()) { chi->snap.parent_cap = c.value().id(); }
    }
    return child;
}

void mint_self_cap(Pid child) noexcept
{
    auto* chi = at(child);
    if (chi == nullptr) { return; }
    /* 必须在继承之后铸：子进程的能力空间是父进程的镜像（下标与代数逐字相同），
     * 提前铸会占掉父进程也要用的下标，把继承挤掉一项。
     * @see docs/v1/子代理-t15-修复说明.md */
    const auto self = chi->caps.create<Process_obj, lib::GAll, Process_obj::full()>(child);
    if (self.has_value()) { chi->snap.self_cap = self.value().id(); }
}

/* ---- 当前工作目录 ---- */

bool get_cwd(Pid pid, char* out, lib::usize cap) noexcept
{
    if (out == nullptr || cap < 2) { return false; }
    const auto* p = at(pid);
    /* 没设过  `/`（新进程不在四个创建路径上逐个初始化，少一处漏一处）。 */
    if (p == nullptr || p->snap.cwd[0] != '/') { out[0] = '/'; out[1] = 0; return true; }
    lib::usize n = 0;
    while (p->snap.cwd[n] != 0 && n + 1 < cap) { out[n] = p->snap.cwd[n]; ++n; }
    out[n] = 0;
    return true;
}

void set_cwd(Pid pid, const char* path) noexcept
{
    auto* p = at(pid);
    if (p == nullptr || path == nullptr) { return; }
    lib::usize n = 0;
    while (path[n] != 0 && n + 1 < Max_cwd) { p->snap.cwd[n] = path[n]; ++n; }
    p->snap.cwd[n] = 0;
}

void copy_cwd(Pid from, Pid to) noexcept
{
    auto* f = at(from);
    auto* t = at(to);
    if (f == nullptr || t == nullptr) { return; }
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

void seed_stdio(Pid pid) noexcept
{
    auto* p = at(pid);
    if (p == nullptr) { return; }
    /* 0/1/2 = 控制台。**没有能力对象**（`cap` 留空）：控制台是内核自带的字符设备，
     * 不是能力空间里的槽位。所以凡是"按 cap 操作"的路径（`release`/`duplicate_slot`/
     * `usable_raw`）都必须先问 `Fd_kind_console` —— 否则会拿 `Slot_id{0,0}` 去动
     * 能力表的第 0 号槽位（那是一个真实存在的槽位！）。 */
    for (lib::u64 fd = 0; fd < 3; ++fd) {
        File_desc d{};
        d.used = true;
        d.kind = Fd_kind_console;
        p->fds[fd] = d;
    }
}

Pid create_root(vm::Address_space as, u64 entry, u64 stack_top, u64 frame_va, u64 trap_stack_pa,
                cap::Space& caps) noexcept
{
    const Pid pid = create_common(No_pid, as, entry, stack_top, frame_va, trap_stack_pa, &caps);
    /* ★ t13/G2：引导起的第一个进程拿到真的 fd 0/1/2（子进程由 `clone` 的 fd 表拷贝继承）。 */
    seed_stdio(pid);
    return pid;
}

/* ★★ ADR-0012 的另一半在**这一行**兑现：
 *    继承（C2 途径 ①）**不要求 `Transfer`**。 */
void inherit_caps(Pid parent, Pid child) noexcept
{
    auto* par = at(parent);
    auto* chi = at(child);
    if (par == nullptr || chi == nullptr) { return; }
    const auto before = chi->caps.live_count();
    g_last_inherit_stat = par->caps.inherit_into(chi->caps);
    g_last_inherit = chi->caps.live_count() - before;

    /* 根目录能力是**继承**来的，不是每进程新铸的：继承把槽位下标与代数逐字镜像过去，
     * 所以父进程那个 `Slot_id` 在子进程里同样有效，把这个编号抄给子进程即可。
     * 漏了这一步的症状是"父进程能建文件、所有子进程一律 EACCES"——
     * 而 shell 的重定向恰好全都发生在子进程里。 */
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
    if (p != nullptr && fd < Max_fds) { p->fds[fd] = d; }
}

/* ★ F3：打开文件描述的表操作。编号从 1 开始（0 = "没有"）。 */
lib::u64 ofd_alloc(Pid pid) noexcept
{
    auto* p = at(pid);
    if (p == nullptr) { return 0; }
    for (lib::u64 i = 1; i <= Max_ofds; ++i) {
        if (!p->ofds[i - 1].used) { p->ofds[i - 1].used = true; return i; }
    }
    return 0;
}

lib::Optional<Ofd> ofd_get(Pid pid, lib::u64 id) noexcept
{
    auto* p = at(pid);
    if (p == nullptr || id == 0 || id > Max_ofds) { return lib::Optional<Ofd>{}; }
    if (!p->ofds[id - 1].used) { return lib::Optional<Ofd>{}; }
    return lib::Optional<Ofd>{ p->ofds[id - 1] };
}

void ofd_set(Pid pid, lib::u64 id, Ofd v) noexcept
{
    auto* p = at(pid);
    if (p == nullptr || id == 0 || id > Max_ofds) { return; }
    p->ofds[id - 1] = v;
}


lib::u32 take_pending(Pid pid) noexcept
{
    auto* p = at(pid);
    if (p == nullptr) { return 0; }
    const lib::u32 ready = p->snap.sig.pending & ~p->snap.sig.blocked;
    for (lib::u32 s = 1; s < Nsig; ++s) {
        if ((ready & (1u << s)) != 0) {
            p->snap.sig.pending &= ~(1u << s);
            return s;
        }
    }
    return 0;
}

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

    /* `SIGKILL`/`SIGSTOP` **不可阻塞**（Linux 语义） */
    p->snap.sig.blocked &= ~((1u << 9) | (1u << 19));
}

lib::u32 blocked_of(Pid pid) noexcept
{
    const auto* p = at(pid);
    return p == nullptr ? 0 : p->snap.sig.blocked;
}

bool raise_signal(Pid pid, lib::u32 sig) noexcept
{
    auto* p = at(pid);
    if (p == nullptr || sig == 0 || sig >= Nsig) { return false; }
    p->snap.sig.pending |= (1u << sig);
    return true;
}

lib::Optional<lib::Slot_id> signal_cap_for_child(Pid parent, Pid child) noexcept
{
    auto* chi = at(child);
    if (chi == nullptr) { return lib::Optional<lib::Slot_id>{}; }
    if (chi->snap.parent != parent) { return lib::Optional<lib::Slot_id>{}; }
    if (chi->snap.parent_cap.index >= cap::Slot_count) { return lib::Optional<lib::Slot_id>{}; }
    return lib::Optional<lib::Slot_id>{ chi->snap.parent_cap };
}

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
    p->snap.state = State::Zombie;
    p->snap.killed_by = sig;
    p->snap.exit_code = 0;
}

lib::u64 exit_status_of(Pid pid) noexcept
{
    const auto* p = at(pid);
    if (p == nullptr) { return 0; }
    /* POSIX 的 wait 状态：被信号杀死 ⇒ 低 7 位是信号号；正常退出 ⇒ 码在 8..15 位 */
    return p->snap.killed_by != 0 ? static_cast<lib::u64>(p->snap.killed_by & 0x7F)
                                  : (p->snap.exit_code << 8);
}

cap::Space& space_of(Pid pid) noexcept
{
    auto* p = at(pid);
    /* 没有这个进程时返回一个**空的空间**（不是野引用）—— 调用方对它的
     * `usable_raw` 一律为假，于是"权限不足"自然地成为结果。 */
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
    return p != nullptr && p->caps.has_object(object, kind);
}

lib::Result<vm::Address_space, vm::Map_err>
copy_user_pages(vm::Address_space const& src) noexcept
{
    auto fresh = vm::create_user_address_space();   // 非 const：下面要用它的可变引用      // 新根表 + 克隆内核半张
    if (!fresh.has_value()) {
        return lib::Result<vm::Address_space, vm::Map_err>{ lib::unexpected(fresh.error()) };
    }
    vm::Address_space out = fresh.value();

    /* ★★ **遍历页表，不要遍历地址**（与 `free_user_pages` 同一条纪律，t10 补）。
     *
     * 旧实现按 4 KiB 步长走满 `USER_LIMIT`（256 GiB）= **6700 万次** `pte_at`，
     * 而绝大多数地址根本没有映射。真实代价 = `vpn2` 的 256 项 + 实际存在的 L1/L0，
     * 大约两千次。t10 在给 `busybox sleep 1` 做墙钟判据时量到了这个代价
     * （一次 `fork` 要好几个**秒**的墙上时间），顺手按 O3 的纪律改掉。 */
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
                if (!arch::pte_is_user(pte)) { continue; }        // 只复制用户页
                const u64 va = (vpn2 << 30) | (vpn1 << 21) | (vpn0 << 12);

                const auto nf = vm::alloc_frame();
                if (!nf.has_value()) {
                    return lib::Result<vm::Address_space, vm::Map_err>{
                        lib::unexpected(vm::Map_err::No_frame) };
                }
                arch::copy_page_pa(nf.value().raw, arch::pte_pa(pte));

                const vm::Map_flags mf{ true,
                                        arch::pte_is_writable(pte),
                                        arch::pte_is_executable(pte),
                                        arch::pte_is_user(pte) };
                const auto m = vm::map(out, va, nf.value(), mf);
                if (!m.has_value()) {
                    vm::free_frame(nf.value());
                    return lib::Result<vm::Address_space, vm::Map_err>{
                        lib::unexpected(m.error()) };
                }
            }
        }
    }

    /* 分配状态也要跟着走（子进程的 brk 从父进程那里接着长） */
    out.brk = src.brk;
    out.mmap_top = src.mmap_top;
    return lib::Result<vm::Address_space, vm::Map_err>{ out };
}

/* 回收**整张用户地址空间**：叶帧 + 页表帧 + 根表帧。
 *
 * ★★ 只回收叶是**不够的**：每次 `clone` 都会新建 1 张根表 + 1 个 L1 + 1 个 L0，
 *    漏掉它们就是每个进程**永久泄漏 3 帧**（帧池前沿被顶高 ⇒ 下一个 `clone` 的
 *    trap 栈地址漂移）。调用约束见头文件：`as` 不能是当前 `satp`。 */
void free_user_pages(vm::Address_space& as) noexcept
{
    const u64 root = as.root.raw;
    if (root == 0) { return; }

    /* ★★ **遍历页表，不要遍历地址**（O3）。
     * 原先按 4 KiB 步长走满 `USER_LIMIT`(256 GiB) ⇒ 每次 reap/exec 要
     * **6400 万次** `pte_at`。改成走表后只访问实际存在的 L1/L0，
     * 而且叶帧回收与中间表回收合成**同一次遍历**。
     *
     * 只走下半天（用户窗口）：上半天那几百项是从引导根表整段搬过来的
     * 共享内核页表 —— 动它们等于把内核自己的映射还进帧池。 */
    const u64 user_vpn2 = vm::USER_LIMIT >> 30;
    for (u64 vpn2 = 0; vpn2 < user_vpn2; ++vpn2) {
        const u64 l1 = arch::pte_load(root, vpn2);
        if (!arch::pte_is_valid(l1) || arch::pte_is_leaf(l1)) { continue; }
        const u64 l1_pa = arch::pte_pa(l1);

        for (u64 vpn1 = 0; vpn1 < arch::Pte_per_table; ++vpn1) {
            const u64 l0 = arch::pte_load(l1_pa, vpn1);
            if (!arch::pte_is_valid(l0) || arch::pte_is_leaf(l0)) { continue; }
            const u64 l0_pa = arch::pte_pa(l0);

            /* 先把这张 L0 里的叶帧还掉（先清 PTE 再还帧，避免悬挂），再还表本身 */
            for (u64 vpn0 = 0; vpn0 < arch::Pte_per_table; ++vpn0) {
                const u64 pte = arch::pte_load(l0_pa, vpn0);
                if (!arch::pte_is_valid(pte) || !arch::pte_is_leaf(pte)) { continue; }
                arch::pte_store(l0_pa, vpn0, 0);
                const u64 pa = arch::pte_pa(pte);
                if (pa != 0) { vm::free_frame(vm::Phys_addr{ pa }); }
            }
            vm::free_frame(vm::Phys_addr{ l0_pa });
        }
        vm::free_frame(vm::Phys_addr{ l1_pa });
    }
    vm::free_frame(vm::Phys_addr{ root });

    /* 置 0 ⇒ 之后任何对这个空间的误用都会走"没有根表"的错误路径，
     * 而不是悄悄遍历已经归还的帧。 */
    as.root = vm::Phys_addr{ 0 };
}

namespace {

/* 释放一个进程**占用的全部资源**并清掉它的记录（地址空间 + trap 栈 + 能力 + fd）。
 * `reap`（僵尸）与 `abandon`（未运行）共用同一条收尾路径。 */
void release_process(Proc& p) noexcept
{
    free_user_pages(p.snap.as);
    if (p.snap.trap_stack_pa != 0) {
        vm::free_frame_run(vm::Phys_addr{ p.snap.trap_stack_pa }, Trap_stack_pages);
    }
    p.snap = Snapshot{};
    p.caps.clear();          // 原地清空（不能用 `= Space{}`，栈装不下）
    for (usize i = 0; i < Max_fds; ++i) { p.fds[i] = File_desc{}; }
    for (usize i = 0; i < Max_ofds; ++i) { p.ofds[i] = Ofd{}; }
    p.used = false;
}

} // namespace

void mark_zombie(Pid pid, u64 code) noexcept
{
    auto* p = at(pid);
    if (p == nullptr) { return; }
    p->snap.state = State::Zombie;
    p->snap.exit_code = code;
}

lib::Optional<Pid> find_zombie_child(Pid parent, Pid wanted) noexcept
{
    for (usize i = 0; i < Max_procs; ++i) {
        const auto& p = g_procs[i];
        if (!p.used || p.snap.parent != parent || p.snap.state != State::Zombie) { continue; }
        /* ★ F4：指定了 pid 就只认它（`wait4(9999)` 不该返回别的孩子）。 */
        if (wanted != No_pid && p.snap.pid != wanted) { continue; }
        return lib::Optional<Pid>{ p.snap.pid };
    }
    return lib::Optional<Pid>{};
}

void reap(Pid pid) noexcept
{
    auto* p = at(pid);
    if (p == nullptr || p->snap.state != State::Zombie) { return; }
    release_process(*p);
}

void abandon(Pid pid) noexcept
{
    auto* p = at(pid);
    /* 只丢**还没跑起来**的那种（`Live` 且从未被 `bind` 到执行体）。
     * 已经跑过的进程走 `mark_zombie` + `reap`。 */
    if (p == nullptr || p->snap.state != State::Live) { return; }

    const Pid parent = p->snap.parent;
    const lib::Slot_id pc = p->snap.parent_cap;
    release_process(*p);

    /* 父进程空间里那份 `Cap<Process,…>`（用来 `kill`/`wait4` 子进程的）也要还 ——
     * 不还的话每失败一次 `clone` 就吃掉父进程一个能力槽。 */
    auto* par = at(parent);
    if (par != nullptr && pc.index < cap::Slot_count) { (void)par->caps.release(pc); }
}

} // namespace kernel::proc
