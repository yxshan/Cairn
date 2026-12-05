/**
 * @brief 进程与信号子系统的 syscall 实现（clone、wait4、kill、sigaction、prlimit64、execve 的装配）。
 * @resp   实现 clone / wait4 / kill / rt_sigaction / rt_sigprocmask / prlimit64 的语义与错误码，以及 execve 的用户栈装配与信号投递。
 * @nonresp 不做分派 —— 分表调度仍留在 `syscall.cpp` 的 `on_user_ecall` 里。
 * @onfail 语义不符时由 b3 的系统调用判据与 `make test` 报红，不降级为警告。
 * @note   单独成文件是为了消掉 `syscall.cpp` 的 Divergent Change（一个文件因多种无关原因被改）。
 */
#include "syscall_internal.hpp"


namespace kernel::syscall {

namespace {

[[nodiscard]] bool can_spawn(proc::Pid parent) noexcept
{
    const auto self = proc::self_signal_cap(parent);
    return self.has_value()
        && proc::space_of(parent).usable_raw(self.value(), cap::Kind::Process,
                                             static_cast<lib::u16>(proc::Process_obj::R::Spawn), 0);
}

// 两种启动路径都在授予结束后调度。失败由同一条回收路径处理。
[[nodiscard]] bool schedule_child(proc::Pid child) noexcept
{
    const auto entity = sched::spawn(&user_entry_fn, "user");
    if (!entity.has_value()) {
        lib::kprintf("[m0] child: sched::spawn 失败（在册 %u/%u，峰 %u）\n",
                     static_cast<unsigned long>(sched::entities_in_use()),
                     static_cast<unsigned long>(sched::Max_entities),
                     static_cast<unsigned long>(sched::entities_peak()));
        proc::abandon(child);
        return false;
    }
    proc::bind(entity.value(), child);
    return true;
}

struct Spawn_grant {
    proc::File_desc fd{};
    cap::Kind kind{};
    lib::u16 rights = 0;
};

[[nodiscard]] lib::i64 prepare_stdio(proc::Pid parent, lib::u64 source, bool input,
                                     Spawn_grant& grant) noexcept
{
    const auto desc = proc::fd_get(parent, source);
    if (!desc.has_value() || !desc.value().used) { return -9; }
    grant.fd = desc.value();
    grant.fd.cloexec = false;
    if (grant.fd.kind == proc::Fd_kind_file) {
        grant.kind = cap::Kind::File;
        grant.rights = static_cast<lib::u16>(input ? fs::File_obj::R::Read : fs::File_obj::R::Write);
    } else if (!input && grant.fd.kind == proc::Fd_kind_console) {
        grant.kind = cap::Kind::CharDevice;
        grant.rights = static_cast<lib::u16>(dev::Console::R::Write);
    } else {
        return -22;
    }
    const auto& space = proc::space_of(parent);
    return space.usable_raw(grant.fd.cap, grant.kind, grant.rights, 0) ? 0 : -13;
}

[[nodiscard]] bool seed_stdio(proc::Pid child, const Spawn_grant (&grants)[3]) noexcept
{
    auto& space = proc::space_of(child);
    for (lib::u64 target = 0; target < 3; ++target) {
        auto fd = grants[target].fd;
        const auto slot = space.install_contents(grants[target].kind, fd.object, grants[target].rights, 0);
        if (!slot.has_value()) { return false; }
        fd.cap = slot.value();
        proc::fd_set(child, target, fd);  // 保留源 OFD，权限槽则独立。
    }
    return true;
}

void fill_spawn_frame(const Exec_space& built, const Arg_list& args, const Arg_list& envs,
                      lib::u64 frame_va) noexcept
{
    arch::Trap_frame frame{};
    // 参数拷贝使用当前硬件页表。单 hart 的 syscall 内不调度，VM 的当前用户空间保持原值。
    const auto parent_root = vm::user_space_root();
    arch::install_satp(built.as.root.raw);
    (void)exec_push_args(built, args, envs, frame);
    arch::install_satp(parent_root);
    arch::store_u64(frame_va + 16, frame.x[2]);
    arch::store_u64(frame_va + 80, frame.x[10]);
    arch::store_u64(frame_va + 88, frame.x[11]);
    arch::store_u64(frame_va + 96, frame.x[12]);
    arch::store_u64(frame_va + 256, built.entry);
    // SPP=0，SPIE=1，FS=Dirty（硬浮点 ABI）。其余寄存器由 trap 栈清零。
    arch::store_u64(frame_va + 264, (1ull << 5) | (3ull << 13));
}

[[nodiscard]] lib::i64 spawn_image(proc::Pid parent, lib::Span<const lib::u8> image,
                                    const Spawn_grant (&grants)[3], const Arg_list& args,
                                    const Arg_list& envs) noexcept
{
    auto built = exec_build_space(image);
    if (!built.has_value()) { return built.error(); }
    const auto trap = clone_trap_stack();
    if (!trap.has_value()) {
        proc::free_user_pages(built.value().as);
        return -12;
    }
    const auto frame_va = proc::trap_stack_top(trap.value()) - sizeof(arch::Trap_frame);
    fill_spawn_frame(built.value(), args, envs, frame_va);
    const auto child = proc::create_child(parent, built.value().as, built.value().entry,
                                         built.value().stack_top, frame_va, trap.value().raw);
    if (child == proc::No_pid) {
        proc::free_user_pages(built.value().as);
        vm::free_frame_run(trap.value(), proc::Trap_stack_pages);
        return -11;
    }
    if (!seed_stdio(child, grants)) { proc::abandon(child); return -24; }
    proc::note_exec(child);
    return schedule_child(child) ? static_cast<lib::i64>(child) : -11;
}

} // namespace

[[nodiscard]] lib::i64 do_spawn_fds(lib::u64 image_fd, Spawn_stdio stdio,
                                     const Arg_list& args, const Arg_list& envs) noexcept
{
    const auto parent = proc::current();
    if (!can_spawn(parent)) { return -1; }
    const auto image = proc::fd_get(parent, image_fd);
    if (!image.has_value() || !image.value().used || image.value().kind != proc::Fd_kind_file) { return -9; }
    if (!proc::space_of(parent).usable_raw(image.value().cap, cap::Kind::File,
                                          static_cast<lib::u16>(fs::File_obj::R::Execute), 0)) { return -13; }
    const lib::u64 sources[]{ stdio.input, stdio.output, stdio.diagnostic };
    Spawn_grant grants[3]{};
    for (lib::u64 target = 0; target < 3; ++target) {
        const auto err = prepare_stdio(parent, sources[target], target == 0, grants[target]);
        if (err != 0) { return err; }
    }
    const auto bytes = fs::entry_span(image.value().object);
    if (!bytes.has_value()) { return -8; }
    return spawn_image(parent, bytes.value(), grants, args, envs);
}

[[nodiscard]] proc::Pid clone_register(proc::Pid me, const proc::Snapshot& s0,
                                              vm::Address_space as, lib::u64 frame_va,
                                              vm::Phys_addr tstack) noexcept
{
    // 原第 60-69 行。失败回 No_pid，回收由调用方做（登记本身也失败了，没有 dtor）。
    const auto cpid = proc::create_child(me, as, s0.entry, s0.stack_top, frame_va, tstack.raw);
    if (cpid == proc::No_pid) {
        lib::kprintf("[m0] clone: 进程表满（Max_procs=%u）\n",
                     static_cast<unsigned long>(proc::Max_procs));
    }
    return cpid;
}

[[nodiscard]] lib::i64 do_clone(lib::u64 sepc) noexcept
{
    const auto me = proc::current();
    if (!can_spawn(me)) { return -1; }
    const auto ms = clone_snapshot(me);
    if (!ms.has_value()) { return -11; }                     // -EAGAIN
    const auto s0 = ms.value();

    //  复制用户页（含栈），因此子进程的栈已经是副本了，不能再 map_user_stack：
    // 那会往同一个 USER_STACK_BASE 再映射一次，必然失败（Already_mapped）。
    auto as = clone_copy_pages(s0);
    if (!as.has_value()) { return -12; }                     // -ENOMEM

    const auto tstack = clone_trap_stack();
    if (!tstack.has_value()) {
        lib::kprintf("[m0] clone: trap 栈分配失败（frames_free=%u）\n",
                     static_cast<unsigned long>(vm::frames_free()));
        proc::free_user_pages(as.value());                   // 刚复制出来的地址空间不能泄漏
        return -12;
    }
    //  子进程的 trap 栈：Trap_stack_pages 页连续帧，帧放在栈顶之下 sizeof(Trap_frame) 字节。
    const lib::u64 ttop     = proc::trap_stack_top(tstack.value());
    const lib::u64 frame_va = ttop - sizeof(arch::Trap_frame);

    clone_copy_frame(s0, frame_va, sepc);

    const auto cpid = clone_register(me, s0, as.value(), frame_va, tstack.value());
    if (cpid == proc::No_pid) {
        proc::free_user_pages(as.value());
        vm::free_frame_run(tstack.value(), proc::Trap_stack_pages);
        return -11;                                          // -EAGAIN
    }

    clone_inherit(me, cpid);
    clone_fd_table(me, cpid);
    if (!schedule_child(cpid)) { return -11; }
    return static_cast<lib::i64>(cpid);                      // 父进程拿到子进程 pid
}


[[nodiscard]] lib::Optional<proc::Snapshot> clone_snapshot(proc::Pid me) noexcept
{
    // 原第 8-14 行。取快照；失败时打日志，-EAGAIN 由调用方回。
    auto ms = proc::get(me);
    if (!ms.has_value()) {
        lib::kprintf("[m0] clone: pid=%u 无快照\n", static_cast<unsigned long>(me));
    }
    return ms;
}


[[nodiscard]] lib::Result<vm::Address_space, vm::Map_err> clone_copy_pages(const proc::Snapshot& s0) noexcept
{
    // 原第 16-23 行。
    auto as = proc::copy_user_pages(s0.as);
    if (!as.has_value()) {
        lib::kprintf("[m0] clone: 复制用户页失败（frames_free=%u）\n",
                     static_cast<unsigned long>(vm::frames_free()));
    }
    return as;
}


[[nodiscard]] lib::Optional<vm::Phys_addr> clone_trap_stack() noexcept
{
    // 原第 25-34 行：分配连续帧并【先清零】（防御性清零，代价 2 页）。
    const auto tstack = vm::alloc_frame_run(proc::Trap_stack_pages);
    if (tstack.has_value()) {
        for (lib::usize i = 0; i < proc::Trap_stack_pages; ++i) {
            arch::zero_page_pa(tstack.value().raw + i * vm::PAGE_SIZE);
        }
    }
    return tstack;
}


void clone_copy_frame(const proc::Snapshot& s0, lib::u64 frame_va, lib::u64 sepc) noexcept
{
    // 原第 44-58 行。抄的必须是 sizeof(Trap_frame) 字节（68 个字）而不是只抄到 sstatus：
    // fork 要继承 FP 状态（POSIX），少抄那 34 个字会让子进程的 f0-f31 全是新帧残值。
    // @see ADR-0020
    for (lib::u64 k = 0; k < sizeof(arch::Trap_frame) / 8; ++k) {
        arch::store_u64(frame_va + k * 8, arch::load_u64(s0.frame_va + k * 8));
    }
    arch::store_u64(frame_va + 80, 0);              // a0 = 0：子进程从 clone 返回 0
    //  子进程必须从 ecall 的下一条指令恢复（照抄会让它把 clone 再执行一遍）。
    arch::store_u64(frame_va + 256, sepc + 4);
}


void clone_inherit(proc::Pid me, proc::Pid cpid) noexcept
{
    // 原第 71-86 行。顺序：先镜像父空间，再铸自己的；cwd 随 fork 继承（POSIX）。
    proc::inherit_caps(me, cpid);
    proc::mint_self_cap(cpid);
    proc::copy_cwd(me, cpid);
    const auto ist = proc::last_inherit_stat();
    if (ist.blocked != 0 || ist.gen_kept != 0) {
        lib::kprintf("[m0] caps: 继承 %u 项，其中目标被占 %u 项、代数不一致 %u 项"
                     "（不一致的 Slot_id 在子进程里会失效）\n",
                     static_cast<unsigned>(ist.copied),
                     static_cast<unsigned>(ist.blocked),
                     static_cast<unsigned>(ist.gen_kept));
    }
}


void clone_fd_table(proc::Pid me, proc::Pid cpid) noexcept
{
    // 原第 103-111 行。fd 表随 fork 过去（POSIX）；能力继承已由 inherit_caps 做过。
    // @see ADR-0012
    // fd_set 为每份继承 fd 保留同一打开描述，不能按值复制共享偏移。
    for (lib::u64 k = 0; k < proc::Max_fds; ++k) {
        const auto d = proc::fd_get(me, k);
        if (d.has_value() && d.value().used) { proc::fd_set(cpid, k, d.value()); }
    }
}


[[nodiscard]] lib::i64 do_wait4(lib::u64 a0, lib::u64 a1, lib::u64 a2) noexcept
{
    // 必须读第一个参数（pid）与第三个参数（options）：两个都不读的实现会让
    // 带具体 pid 的等待（`wait4(9999)`）返回别的子进程（实测回到 2）、
    // 让 `WNOHANG` 阻塞。语义（Linux）：
    //   · `a0 > 0`：只等那个 pid；不是自己的孩子回 `-ECHILD`；已经收过也回 `-ECHILD`；
    //   · `a0 == -1` 或 `0`：任意子进程（v1 没有进程组，`0` 与 `-1` 等价）；
    //   · `a0 < -1`：进程组等待，v1 不支持，回 `-EINVAL`（不假装支持）；
    //   · `a2 & WNOHANG(1)`：有僵尸立刻收，没有立刻回 `0`（不阻塞）；
    //     `WUNTRACED(2)`/`WCONTINUED(8)` v1 接受并忽略（我们从不停止/继续子进程，
    //     语义上等价于"没有可报告的状态变化"）；其它位回 `-EINVAL`。
    const auto me = proc::current();
    const auto o = wait4_parse_opts(a0, a2);
    if (o.err != 0) { return o.err; }
    if (o.target != proc::No_pid && proc::find_child(me, o.target) == proc::No_pid) {
        return static_cast<lib::i64>(-10);                              // -ECHILD
    }
    return wait4_scan(me, o.target, o.nohang, a1);
}


Wait4_opts wait4_parse_opts(lib::u64 a0, lib::u64 a2) noexcept
{
    Wait4_opts r{ 0, proc::No_pid, false };
    const auto want = static_cast<lib::i64>(a0);
    const lib::u64 opts = a2;
    if (want < -1 || (opts & ~(1ull | 2ull | 8ull)) != 0) {
        r.err = -22;                                                      // -EINVAL
        return r;
    }
    r.target = (want > 0) ? static_cast<proc::Pid>(want) : proc::No_pid;
    r.nohang = (opts & 1ull) != 0;
    // `a2` 的其它位要在日志里显式登记，而不只是写在代码注释里：
    // `WUNTRACED(2)`/`WCONTINUED(8)` 在 v1 不可能有可报告的状态变化
    // （我们从不停止/继续子进程），所以"接受并忽略"是语义等价 ——
    // 但它必须在日志里看得见，否则"未支持"与"没有变化"就分不清了。
    if ((opts & (2ull | 8ull)) != 0) {
        lib::kprintf("[m0] wait4: options=0x%x（WUNTRACED/WCONTINUED：v1 从不停止子进程"
                     " ⇒ 无可报告的状态变化，按等价语义处理）\n",
                     static_cast<unsigned long>(opts));
    }
    return r;
}


lib::i64 wait4_write_status(lib::u64 status_va, lib::u64 code) noexcept
{
    if (status_va == 0) { return 0; }
    if (!vm::user_ok(status_va, 4, true)) { return -14; }
    const lib::u8 st[4] = { static_cast<lib::u8>(code & 0xFF),
                            static_cast<lib::u8>((code >> 8) & 0xFF), 0, 0 };
    arch::copy_to_user(status_va, st, 4);
    return 0;
}


void wait4_reclaim(proc::Pid z) noexcept
{
    //  收尸之前先把它的 fd 收掉：被信号杀死的进程走不到 `exit`
    // 系统调用（它由 `deliver_signal` 直接 `sched::exit_current`），
    // 于是它持有的管道端只能在这里回收。
    release_all_fds(z);
    proc::reap(z);
    // 收尸之后立刻回收已死的执行体槽位：不然一个批次里 fork
    // 超过 `Max_entities` 就开始失败（容量探针实测卡在第 15 次）。
    const lib::usize freed = sched::reclaim_dead();
    if (freed != 0) {
        lib::kprintf("[m0] sched: 回收 %u 个已死执行体（在册 %u/%u，峰值 %u）\n",
                     static_cast<unsigned long>(freed),
                     static_cast<unsigned long>(sched::entities_in_use()),
                     static_cast<unsigned long>(sched::Max_entities),
                     static_cast<unsigned long>(sched::entities_peak()));
    }
}


lib::i64 wait4_reap_one(proc::Pid z, lib::u64 status_va) noexcept
{
    //  POSIX 的 wait 状态统一由 `exit_status_of` 给出：
    // 正常退出时退出码在 8..15 位；被信号杀死时低 7 位是信号号（WIFSIGNALED）。
    const u64 code = proc::exit_status_of(z);
    const lib::i64 w = wait4_write_status(status_va, code);
    if (w != 0) { return w; }
    wait4_reclaim(z);
    return static_cast<lib::i64>(z);
}


lib::i64 wait4_scan(proc::Pid me, proc::Pid target, bool nohang, lib::u64 status_va) noexcept
{
    for (;;) {
        const auto epoch = sched::event_epoch();
        const auto z = proc::find_zombie_child(me, target);
        if (z.has_value()) { return wait4_reap_one(z.value(), status_va); }
        if (!proc::has_children(me)) { return static_cast<lib::i64>(-10); }  // -ECHILD
        if (nohang) { return 0; }                // F4：WNOHANG 不阻塞，无事回 0
        const auto result = wait_event({sched::Wait_kind::Process, 0}, epoch, sched::No_deadline);
        if (result < 0) { return result; }
    }
}


[[nodiscard]] lib::i64 do_rt_sigaction(lib::u64 a0, lib::u64 a1, lib::u64 a2, lib::u64 a3) noexcept
{
    //  rt_sigaction(sig, act*, oldact*, sigsetsize)。
    //
    // 布局是 musl 实际传过来的那个内核结构（实测得来，不是照抄某份文档）：
    // handler@0（8 B）、sa_flags@8（8 B）、sa_mask@16（8 B，因为 sigsetsize = 8）
    // 一共 24 字节。没有 `sa_restorer` —— 返回地址由内核的蹦床页给。
    //
    // 佐证（`riscv64-elf-objdump -d user/busybox`，`__libc_sigaction` @0xb9bbe）：
    // `lw a4,136(a5)`  读用户态结构的 sa_flags（136 = 8 + 128 的 sa_mask）
    // `sd a3,0(sp)` / `sd a4,8(sp)` / memcpy(sp+16, a5+8, 8)   内核结构 24 B
    // `li a3,8`        sigsetsize
    // 旧实现按 `{handler@0, sa_mask@8, sa_flags@16, sa_restorer@24}` 读
    // `sa_flags` 落在掩码中段、`sa_restorer` 是垃圾（handler 的偏移恰好相同，
    // 所以老的信号判据"碰巧过"）。
    const auto sig = static_cast<lib::u32>(a0);
    const lib::i64 bad = sigaction_validate(a0, a3);
    if (bad != 0) { return bad; }
    const auto me = proc::current();
    lib::u64 oh = 0, ofl = 0;
    proc::handler_of(me, sig, oh, ofl);

    const lib::i64 w = sigaction_write_old(a2, oh, ofl);
    if (w != 0) { return w; }
    return sigaction_install(me, sig, a1);
}


[[nodiscard]] lib::i64 sigaction_validate(lib::u64 sig_w, lib::u64 sigsetsize) noexcept
{
    const auto sig = static_cast<lib::u32>(sig_w);
    if (sig == 0 || sig >= proc::Nsig || proc::sig_uncatchable(sig)) {
        return static_cast<lib::i64>(-22);                                     // -EINVAL
    }
    //  `sigsetsize` 必须是 sigset_t 的大小（实测 musl 传 8）。Linux 同样校验，
    // 不校验就等于接受任意布局的指针。
    if (sigsetsize != 8) {
        lib::kprintf("[m0] rt_sigaction: sigsetsize=%u != 8 ⇒ -EINVAL\n",
                     static_cast<unsigned long>(sigsetsize));
        return static_cast<lib::i64>(-22);                                     // -EINVAL
    }
    return static_cast<lib::i64>(0);
}


[[nodiscard]] lib::i64 sigaction_write_old(lib::u64 a2, lib::u64 oh, lib::u64 ofl) noexcept
{
    constexpr lib::u64 kKsa_size = 24;
    if (a2 == 0) { return static_cast<lib::i64>(0); }
    if (!vm::user_ok(a2, kKsa_size, true)) { return static_cast<lib::i64>(-14); }
    lib::u8 ob[kKsa_size]{};
    wr_le64(ob + 0, oh);
    wr_le64(ob + 8, ofl);                         // sa_flags
    wr_le64(ob + 16, 0);                          // sa_mask（v1 不保存掩码）
    arch::copy_to_user(a2, ob, sizeof(ob));
    return static_cast<lib::i64>(0);
}


[[nodiscard]] lib::i64 sigaction_install(proc::Pid me, lib::u32 sig, lib::u64 a1) noexcept
{
    constexpr lib::u64 kKsa_size = 24;
    if (a1 == 0) { return static_cast<lib::i64>(0); }
    if (!vm::user_ok(a1, kKsa_size, false)) { return static_cast<lib::i64>(-14); }
    lib::u8 nb[kKsa_size]{};
    arch::copy_from_user(nb, a1, sizeof(nb));
    proc::set_handler(me, sig, rd_le64(nb + 0), rd_le64(nb + 8));
    return static_cast<lib::i64>(0);
}


namespace {
lib::i64 process_group_access(proc::Pid me, proc::Pid target, proc::Process_obj::R right) noexcept
{
    const auto slot = target == me ? proc::self_signal_cap(me) : proc::signal_cap_for_child(me, target);
    if (!slot.has_value()) { return -3; }
    return proc::space_of(me).usable_raw(slot.value(), cap::Kind::Process, static_cast<lib::u16>(right), 0)
        ? 0 : -1;
}
} // namespace

lib::i64 do_getpgid(lib::u64 pid) noexcept
{
    const auto request = static_cast<lib::i32>(pid);
    if (request < 0) { return -22; }
    const auto me = proc::current();
    const auto target = request == 0 ? me : static_cast<proc::Pid>(request);
    if (target != me) {
        const auto rc = process_group_access(me, target, proc::Process_obj::R::Wait);
        if (rc != 0) { return rc; }
    }
    const auto group = proc::group_of(target);
    return group == proc::No_pid ? -3 : static_cast<lib::i64>(group);
}

lib::i64 do_setpgid(lib::u64 pid, lib::u64 pgid) noexcept
{
    const auto request = static_cast<lib::i32>(pid);
    const auto group = static_cast<lib::i32>(pgid);
    if (request < 0 || group < 0) { return -22; }
    const auto me = proc::current();
    const auto target = request == 0 ? me : static_cast<proc::Pid>(request);
    const auto rc = process_group_access(me, target, proc::Process_obj::R::Signal);
    if (rc != 0) { return rc; }
    switch (proc::set_group(me, target, group == 0 ? target : static_cast<proc::Pid>(group))) {
    case proc::Group_error::None:
        sched::notify({sched::Wait_kind::Console, dev::Console_object});
        return 0;
    case proc::Group_error::No_process: return -3;
    case proc::Group_error::After_exec: return -13;
    case proc::Group_error::Permission: return -1;
    }
    return -1;
}

[[nodiscard]] lib::i64 do_kill(lib::u64 a0, lib::u64 a1) noexcept
{
    // kill(pid, sig) 也必须过能力（第 647 行的规则，参见 S5.3）：
    // `pid` 只在该调用者已持有的
    // `Cap<Process>` 里解析，非子进程一律回 `ESRCH`（不靠猜 pid 来授权）。
    const auto me = proc::current();
    const auto target = static_cast<proc::Pid>(a0);
    const auto sig = static_cast<lib::u32>(a1);
    if (sig == 0 || sig >= proc::Nsig) { return -22; }  // -EINVAL

    lib::Slot_id cap{};
    if (target == me) {
        const auto c = proc::self_signal_cap(me);
        if (!c.has_value()) { return -3; }               // -ESRCH
        cap = c.value();
    } else {
        if (proc::find_child(me, target) == proc::No_pid) {
            return -3;                                  // -ESRCH
        }
        const auto c = proc::signal_cap_for_child(me, target);
        if (!c.has_value()) { return -3; }
        cap = c.value();
    }
    // 运行期检查：必须在槽位层真的持有带 `Signal` 的 `Cap<Process>`
    // （静态类型只给权利上界；跨主体传过之后，实际授予可能更窄）。
    if (!proc::space_of(me).usable_raw(cap, cap::Kind::Process,
                                       static_cast<lib::u16>(proc::Process_obj::R::Signal),
                                       0)) {
        return -1;                                      // -EPERM
    }
    if (!proc::raise_signal(target, sig)) { return -3; }
    return static_cast<lib::i64>(0);
}


[[nodiscard]] lib::i64 do_rt_sigprocmask(lib::u64 a0, lib::u64 a1, lib::u64 a2) noexcept
{
    /* rt_sigprocmask(how, set*, oldset*, sigsetsize) */
    const auto me = proc::current();
    const lib::u32 old = proc::blocked_of(me);
    lib::u32 set = 0;
    if (a1 != 0) {
        if (!vm::user_ok(a1, 8, false)) { return static_cast<lib::i64>(-14); }
        lib::u8 sb[8]{};
        arch::copy_from_user(sb, a1, sizeof(sb));
        set = rd_le32(sb);
    }
    proc::set_blocked(me, set, static_cast<lib::u32>(a0));
    if (a2 != 0) {
        if (!vm::user_ok(a2, 8, true)) { return static_cast<lib::i64>(-14); }
        lib::u8 ob[8]{};
        wr_le32(ob, old);
        arch::copy_to_user(a2, ob, sizeof(ob));
    }
    return 0;
}


[[nodiscard]] lib::i64 do_prlimit64(lib::u64 a0, lib::u64 a1, lib::u64 a2,
                                           lib::u64 a3) noexcept
{
    /* 资源上限查询：v1 只做只读，改上限的请求回 `-EPERM`（不假装能改）。 */
    // `new != 0`（想改上限）回 `-EPERM` —— 不假装能改。
    if (a0 != 0 && a0 != static_cast<lib::u64>(proc::current())) {
        return static_cast<lib::i64>(-3);                               // -ESRCH
    }
    if (a2 != 0) { return static_cast<lib::i64>(-1); }                  // -EPERM
    if (a3 == 0 || !vm::user_ok(a3, 16, true)) { return static_cast<lib::i64>(-14); }
    lib::u64 cur = ~0ull, max = ~0ull;
    switch (a1) {
    case 2:  cur = max = vm::USER_HEAP_MAX - vm::USER_HEAP_BASE; break;   // RLIMIT_DATA
    case 3:  cur = max = vm::USER_STACK_PAGES * vm::PAGE_SIZE; break;     // RLIMIT_STACK
    case 4:  cur = max = 0; break;                                        // RLIMIT_CORE
    case 7:  cur = max = proc::Max_fds; break;                            // RLIMIT_NOFILE
    case 9:  cur = max = vm::USER_LIMIT; break;                           // RLIMIT_AS
    default: break;                                                       // 其余 = 无限
    }
    lib::u8 rl[16]{};
    wr_le64(rl + 0, cur);
    wr_le64(rl + 8, max);
    arch::copy_to_user(a3, rl, sizeof(rl));
    return 0;
}



} // namespace kernel::syscall
