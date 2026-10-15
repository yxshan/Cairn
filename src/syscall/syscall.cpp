#include <kernel/arch/mem.hpp>
#include <kernel/lib/assert.hpp>
#include <kernel/lib/console.hpp>
#include <kernel/sched/sched.hpp>
#include <kernel/fs/fs.hpp>
#include <kernel/proc/proc.hpp>
#include <kernel/vm/address_space.hpp>
#include <kernel/vm/elf.hpp>
#include <kernel/syscall/syscall.hpp>
#include <kernel/vm/addr.hpp>


namespace kernel::syscall {

namespace {

using lib::u64;

/* `write(fd, buf, len)` —— v1 只支持 fd = 1/2（stdout/stderr），直接打到控制台。
 *
 * ⚠️ S4.4「用户输入不可信」在这里只做到**最低限度**：检查长度上界、
 *    并要求缓冲区落在用户窗口内。完整的用户指针校验（跨页、只读、缺页）
 *    是后续的事——**这条限制写进 V8 记录，不假装做到了**。 */
constexpr u64 kMax_write = 256;

/* `execve` 的实质：**换掉**当前进程的地址空间与程序。成功时返回 `true`，
 * 调用方直接走 `sret` 路径（`sepc`/`sp` 已改好）。 */
/* 从用户内存读一个 C 字符串：**逐字节读到 NUL**，不是"固定读 N 字节"。
 *
 * 为什么必须这样：固定读 `sizeof(buf)-1` 字节会在字符串**靠近页尾**时越过映射末尾 ——
 * 实测踩到（`ls` 把 `"/"` 放在用户栈顶，读 63 字节直接撞上 `0x24000`）：
 *   EXCEPTION scause=0xd stval=0x24000 sepc=<copy_from_user 里的 lbu> spp=1
 * **所有从用户内存读路径的地方都必须走这里。** */
void read_user_cstr(lib::u64 uva, char* out, lib::usize cap) noexcept
{
    lib::usize n = 0;
    while (n + 1 < cap) {
        lib::u8 c = 0;
        arch::copy_from_user(&c, uva + n, 1);
        if (c == 0) { break; }
        out[n] = static_cast<char>(c);
        ++n;
    }
    out[n] = 0;
}


[[nodiscard]] bool str_eq(const char* a, const char* b) noexcept
{
    lib::usize i = 0;
    while (a[i] != 0 && b[i] != 0) { if (a[i] != b[i]) { return false; } ++i; }
    return a[i] == b[i];
}

inline lib::u64 rd_le64(const lib::u8* p) noexcept
{
    lib::u64 v = 0;
    for (int i = 7; i >= 0; --i) { v = (v << 8) | p[i]; }
    return v;
}
inline lib::u32 rd_le32(const lib::u8* p) noexcept
{
    return static_cast<lib::u32>(p[0]) | (static_cast<lib::u32>(p[1]) << 8) |
           (static_cast<lib::u32>(p[2]) << 16) | (static_cast<lib::u32>(p[3]) << 24);
}
inline void wr_le64(lib::u8* p, lib::u64 v) noexcept
{
    for (int i = 0; i < 8; ++i) { p[i] = static_cast<lib::u8>(v >> (i * 8)); }
}
inline void wr_le32(lib::u8* p, lib::u32 v) noexcept
{
    for (int i = 0; i < 4; ++i) { p[i] = static_cast<lib::u8>(v >> (i * 8)); }
}

/* ★ B1：`execve` 的参数。
 *
 * 字符串已经**从用户内存拷进内核缓冲** —— 因为 `exec_into` 会释放调用方的地址空间，
 * 之后再也读不到那些字符串了。
 *
 * 这里的裸指针是**文件内类型**（`Arg_list` 与 `exec_into` 都不出这个翻译单元），
 * 不违反 F10（F10 管的是**模块接口**）。 */
inline constexpr lib::usize Max_args = 8;

struct Arg_list {
    const char* item[Max_args]{};   // F14
    lib::u64    len[Max_args]{};
    lib::u64    count = 0;
};

/* 把 `argv`/`envp` 写进新栈，并按 psABI 摆好入口布局：
 *
 *     高地址  [ 字符串们 ]
 *             [ envp[] , NULL ]
 *             [ argv[] , NULL ]
 *     低地址  [ argc ]                 ← sp（同时也是 a1 指向的位置）
 *
 * 同时 `a0 = argc`、`a1 = argv`、`a2 = envp`。 */
[[nodiscard]] bool push_arg_block(lib::u64 stack_top, const Arg_list& args, const Arg_list& envs,
                                  arch::Trap_frame& f) noexcept
{
    lib::u64 arg_ptr[Max_args]{};
    lib::u64 env_ptr[Max_args]{};
    lib::u64 sp = stack_top;

    /* ① 字符串：从栈顶往下放 */
    for (lib::u64 i = 0; i < args.count; ++i) {
        const lib::u64 n = args.len[i] + 1;      // 含结尾的 0
        sp -= n;
        arch::copy_to_user(sp, args.item[i], args.len[i]);
        const lib::u8 z = 0;
        arch::copy_to_user(sp + args.len[i], &z, 1);
        arg_ptr[i] = sp;
    }
    for (lib::u64 i = 0; i < envs.count; ++i) {
        const lib::u64 n = envs.len[i] + 1;
        sp -= n;
        arch::copy_to_user(sp, envs.item[i], envs.len[i]);
        const lib::u8 z = 0;
        arch::copy_to_user(sp + envs.len[i], &z, 1);
        env_ptr[i] = sp;
    }

    /* ② 指针数组 + argc，整体 16 字节对齐。
     *
     * ★ **不再留"16 字节余量"**（原来这里是 `sp - slots*8 - 16`）。那段代码最初是为了
     *   躲开一个现象：「入口的 `sp` 比 `&argc` 高 16 字节（根因未定）」，于是程序的
     *   自己的栈帧会压掉 `argc` / `argv[0]` 两个 slot。
     *   现在根因已定（t4：`arch_trap_entry` 在保存 `x5` **之前**就把它当临时寄存器用，
     *   把用户的 `t0` 踩成了"陷入时的用户 sp"），当时看到的"高 16 字节"是**测量假象**：
     *   那是在 `_start` 的序言之后读 `sp`，把自己的栈帧算了进去。
     *   帧里的 `x[2]` 一直是准确的 `base`（`a1` 也一直对），所以这里本来就不需要余量。
     *   —— 去掉它才能让"参数块就压在当前 `sp` 上、程序的帧往下长"这个不变量**可判别**：
     *   若哪天入口 `sp` 再偏，argv 门禁会立刻炸，而不是被这 16 字节悄悄吃掉。 */
    const lib::u64 slots = 1 + args.count + 1 + envs.count + 1;
    const lib::u64 base = (sp - slots * 8) & ~0xFull;
    lib::u64 at = base;

    lib::u8 w[8]{};
    const auto put = [&at, &w](lib::u64 v) noexcept {
        wr_le64(w, v);
        arch::copy_to_user(at, w, 8);
        at += 8;
    };
    put(args.count);
    for (lib::u64 i = 0; i < args.count; ++i) { put(arg_ptr[i]); }
    put(0);                                       // argv 结束
    for (lib::u64 i = 0; i < envs.count; ++i) { put(env_ptr[i]); }
    put(0);                                       // envp 结束

    /* ★ **直接用 `base`**（就是上面 `put` 用的同一个值）——
     *   原来这里用 `at` 反推 `argv_va`，等于把已经算对的东西再算一遍，
     *   多一个出错的机会，实测也确实错了。 */
    f.x[2]  = base;                               // sp 指向 argc
    f.x[10] = args.count;                         // a0 = argc
    f.x[11] = base + 8;                           // a1 = argv
    f.x[12] = base + (args.count + 2) * 8;        // a2 = envp
    return true;
}

/* 从**用户内存**读一个 `char*[]`（`argv` / `envp`）到内核缓冲。
 * 必须在**调用方**的地址空间里做 —— `exec_into` 随后会把它释放掉。 */
void read_arg_list(lib::u64 uptr, Arg_list& out, char (*store)[48]) noexcept
{
    if (uptr == 0) { return; }
    for (lib::u64 i = 0; i < Max_args; ++i) {
        lib::u8 p[8]{};
        arch::copy_from_user(p, uptr + i * 8, 8);
        const lib::u64 str_va = rd_le64(p);
        if (str_va == 0) { break; }                    // NULL 结束

        /* ★ **逐字节读到 NUL 为止**，不是"固定读 N 字节"。
         *   固定读会**越过用户字符串的末尾** —— 实测踩到：字符串正好在栈顶附近，
         *   多读的那几十字节越过了栈的最后一页，`scause=0xd stval=0x24000`（load page fault）。 */
        lib::u64 n = 0;
        while (n + 1 < sizeof(store[0])) {
            lib::u8 c = 0;
            arch::copy_from_user(&c, str_va + n, 1);
            if (c == 0) { break; }
            store[i][n] = static_cast<char>(c);
            ++n;
        }
        store[i][n] = 0;
        out.item[i] = store[i];
        out.len[i] = n;
        out.count = i + 1;
    }
}

[[nodiscard]] bool exec_into(lib::Span<const lib::u8> img, arch::Trap_frame& f,
                             const Arg_list& args, const Arg_list& envs) noexcept
{
    const auto me = proc::current();
    auto snap = proc::get(me);                 // 非 const：free_user_pages 要改页表
    if (!snap.has_value()) { return false; }

    auto fresh = vm::create_user_address_space();
    if (!fresh.has_value()) { return false; }

    const auto loaded = vm::load_elf(fresh.value(), img);
    if (!loaded.has_value()) {
        /* ★ **明确报出原因**。原来这里静默 `return false` ⇒ `execve` 只回 -ENOEXEC，
         *   从用户侧根本看不出是"镜像末端压到了用户栈窗口"还是别的。
         *   同时把这份**半装好**的地址空间还回去（不还就是每次失败泄漏一整张 AS）。 */
        lib::kprintf("[m0] execve: ELF 装载失败 err=%u（镜像末端必须 <= USER_STACK_BASE=0x%x）\n",
                     static_cast<unsigned long>(static_cast<unsigned>(loaded.error())),
                     static_cast<unsigned long>(vm::USER_STACK_BASE));
        proc::free_user_pages(fresh.value());
        return false;
    }

    const auto stop = vm::map_user_stack(fresh.value());
    if (!stop.has_value()) {
        lib::kprintf("[m0] execve: 用户栈映射失败 err=%u\n",
                     static_cast<unsigned long>(static_cast<unsigned>(stop.error())));
        proc::free_user_pages(fresh.value());
        return false;
    }

    /* ★★ **内核栈水位自检（R2 的守门人）。**
     *    `execve` 是内核里最深的一条调用链：到这里为止已经压了
     *    `arch_trap_entry` 的 272 B 帧 + `arch_dispatch_trap` 16 B +
     *    `on_user_ecall` 2432 B + 本函数的帧 —— 而 1 页 trap 栈只给 3824 B。
     *    （实测：把 `Trap_stack_pages` 临时改回 1，这个断言立刻炸，
     *      自检点上的 `sp` 比 trap 栈下界低 192 B；2 页时余量 3904 B。）
     *    这不是"探测症状"，而是把"trap 栈够用"变成**每次 execve 都检查的不变式**：
     *    真不够时立刻死在这里，而不是悄悄地改写下面那一帧（可能是页表）。 */
    KASSERT(arch::read_sp() >= snap.value().frame_va + 272
                                  - proc::Trap_stack_pages * vm::PAGE_SIZE);

    /* ★ **先切 `satp`，再回收旧地址空间。**
     *   `free_user_pages` 现在连旧空间的**根表**一起还回帧池（不还的话每个进程
     *   永久泄漏 3 张页表帧，帧池前沿被抬高 ⇒ 下一个 clone 的 trap 栈地址漂移），
     *   因此不能留下"`satp` 仍指向已归还的帧"这种窗口 —— 哪怕期间恰好不分配。 */
    auto old_as = snap.value().as;

    auto s = snap.value();
    s.as = fresh.value();
    s.entry = loaded.value().entry;
    s.stack_top = stop.value();
    proc::update(me, s);

    vm::install_user_space(fresh.value());     // 切 satp（内核半张是克隆来的）
    proc::free_user_pages(old_as);             // 旧空间（含它的根表）此刻已不在 satp 上

    f.sepc = loaded.value().entry;
    /* ★ B1：真的摆 argv/envp（原来这里写死 `argc = 0`） */
    if (!push_arg_block(stop.value(), args, envs, f)) { return false; }

    return true;
}

/* 在"要回用户态"之前投递一个信号。
 *
 * **按进程自己的 trap 帧操作**（`snapshot.frame_va`），所以它只需要 pid ——
 * 调用点可以是调度切换钩子，也可以是系统调用的收尾。
 * 返回 `false` 表示进程已被这个信号终止（调用方要处理它的执行体）。 */
[[nodiscard]] bool deliver_signal(proc::Pid pid) noexcept
{
    const auto snap = proc::get(pid);
    if (!snap.has_value() || snap.value().state != proc::State::Live) { return true; }

    const lib::u32 sig = proc::take_pending(pid);
    if (sig == 0) { return true; }

    lib::u64 h = 0, rest = 0;
    proc::handler_of(pid, sig, h, rest);

    if (h == proc::Sig_ign) { return true; }                 // 忽略

    if (h == proc::Sig_dfl) {
        if (!proc::sig_default_terminates(sig)) { return true; }   // 默认忽略（SIGCHLD 等）
        lib::kprintf("[m0] sig: pid=%u terminated by signal %u (default action)\n",
                     static_cast<unsigned long>(pid), static_cast<unsigned long>(sig));
        proc::mark_signalled(pid, sig);
        return false;
    }

    /* ---- 调用处理器 ----
     * 把**当前上下文**（272 字节 = 一个 `Trap_frame`）压到用户栈上，
     * 然后让 `sret` 落到处理器；`ra` 指向用户提供的蹦床，它 `ecall rt_sigreturn`。 */
    const lib::u64 fv = snap.value().frame_va;
    const lib::u64 old_sp = arch::load_u64(fv + 16);
    const lib::u64 new_sp = (old_sp - 272) & ~0xFull;        // 16 字节对齐

    lib::u8 ctx[272]{};
    for (lib::u64 i = 0; i < 34; ++i) { wr_le64(ctx + i * 8, arch::load_u64(fv + i * 8)); }
    arch::copy_to_user(new_sp, ctx, sizeof(ctx));            // 存到**用户栈**

    arch::store_u64(fv + 16, new_sp);                        // sp  = 上下文之上
    arch::store_u64(fv + 80, sig);                           // a0  = 信号号
    arch::store_u64(fv + 8, rest);                           // ra  = 用户蹦床
    arch::store_u64(fv + 256, h);                            // sepc = 处理器
    lib::kprintf("[m0] sig: pid=%u -> handler 0x%x (sig %u, restorer 0x%x)\n",
                 static_cast<unsigned long>(pid), static_cast<unsigned long>(h),
                 static_cast<unsigned long>(sig), static_cast<unsigned long>(rest));
    return true;
}

constinit bool     g_exited = false;
constinit lib::u64 g_exit_code = 0;

[[nodiscard]] bool user_range_ok(u64 uva, u64 len) noexcept
{
    if (len > kMax_write) { return false; }
    if (len == 0) { return false; }
    if (!vm::in_user_window(uva)) { return false; }
    return vm::in_user_window(uva + len - 1);       // 不跨出用户窗口
}

} // namespace

void on_user_ecall(arch::Trap_frame& f) noexcept
{
    const u64 nr = f.x[17];                     // a7 = 系统调用号
    const u64 a0 = f.x[10];
    const u64 a1 = f.x[11];
    const u64 a2 = f.x[12];
    const u64 a3 = f.x[13];

    switch (nr) {
    case Nr_execve: {
        char path[64]{};
        read_user_cstr(a0, path, sizeof(path));

        const auto e = fs::open(path);
        if (!e.has_value()) { f.x[10] = static_cast<u64>(-2); break; }        // -ENOENT
        const auto span = fs::entry_span(e.value());
        if (!span.has_value()) { f.x[10] = static_cast<u64>(-8); break; }     // -ENOEXEC

        /* ★ B1：真的把 `argv`/`envp` 读进来 —— 必须**趁现在**（旧地址空间还在） */
        char arg_buf[Max_args][48]{};
        char env_buf[Max_args][48]{};
        Arg_list args{};
        Arg_list envs{};
        read_arg_list(a1, args, arg_buf);
        read_arg_list(a2, envs, env_buf);

        if (!exec_into(span.value(), f, args, envs)) { f.x[10] = static_cast<u64>(-8); break; }
        return;                                     // 成功：sepc/sp 已改，正常 sret
    }

    case Nr_write: {
        /* a0 = fd、a1 = buf、a2 = count */
        if (!user_range_ok(a1, a2)) { f.x[10] = static_cast<u64>(-14); break; }   // -EFAULT

        if (a0 >= 3) {
            /* fd >= 3：只可能是**管道的写端**（v1 的 fs 是只读的，没有可写的文件）。
             * 编译期的权利类型在 fd 这一层被擦掉了，所以这里做**运行期**检查。 */
            const auto me = proc::current();
            const auto d = proc::fd_get(me, a0);
            if (!d.has_value() || !d.value().used || d.value().kind != 2 ||
                !proc::space_of(me).usable_raw(d.value().cap, cap::Kind::Channel,
                                               static_cast<lib::u16>(ipc::Channel::R::Send),
                                               lib::GAll.mask)) {
                f.x[10] = static_cast<u64>(-9); break;                           // -EBADF
            }
            lib::u8 tmp[kMax_write]{};
            const u64 want = (a2 < kMax_write) ? a2 : kMax_write;
            arch::copy_from_user(tmp, a1, static_cast<lib::usize>(want));
            const auto w = ipc::pipe_write(static_cast<lib::usize>(d.value().object), tmp,
                                           static_cast<lib::usize>(want));
            f.x[10] = w.has_value() ? w.value() : static_cast<u64>(-5);
            break;
        }

        /* 1/2 = stdout/stderr ⇒ 控制台 */
        if (a0 != 1 && a0 != 2) { f.x[10] = static_cast<u64>(-9); break; }       // -EBADF
        lib::u8 tmp[kMax_write]{};
        const u64 want = (a2 < kMax_write) ? a2 : kMax_write;
        arch::copy_from_user(tmp, a1, static_cast<lib::usize>(want));
        char s[kMax_write + 1]{};
        for (u64 k = 0; k < want; ++k) { s[k] = static_cast<char>(tmp[k]); }
        lib::kprintf("%s", s);
        f.x[10] = want;
        break;
    }
    case Nr_brk: {
        /* brk(addr) —— 堆在 `[USER_HEAP_BASE, USER_HEAP_MAX)` */
        /* **失败时返回原断点**（不是错误码）—— POSIX 的 `brk` 惯例，
         * 也是 V9 的判据："耗尽时 `brk` 返回原值"。`user_brk(0)` 表示只查询。 */
        const auto r = vm::user_brk(a0);
        if (r.has_value()) { f.x[10] = r.value(); break; }
        const auto cur = vm::user_brk(0);
        f.x[10] = cur.has_value() ? cur.value() : 0;
        break;
    }
    case Nr_mmap: {
        /* mmap(addr, len, prot, flags, fd, off) —— v1 只做**匿名**映射：
         * 其余参数一律忽略（没有文件映射、没有共享）。 */
        const auto r = vm::user_mmap(a1);
        f.x[10] = r.has_value() ? r.value() : static_cast<u64>(-12);
        break;
    }
    case Nr_munmap: {
        const auto r = vm::user_munmap(a0, a1);
        f.x[10] = r.has_value() ? 0 : static_cast<u64>(-22);                     // -EINVAL
        break;
    }
    case Nr_clone: {
        /* clone(flags, stack, ptid, tls, ctid) —— v1 只接受 `clone(SIGCHLD, 0)`：
         * `flags` 一律忽略（无线程、无命名空间、无 `CLONE_VFORK`）。
         *
         * ★ **fork 语义**：子进程从**同一个 `ecall` 之后**继续跑，但 `a0 = 0`。
         *   所以复制的是**当前陷入帧**，只把 `x[10]` 改 0 ——
         *   不能指向 ELF 入口（那会让子进程从程序开头重跑）。 */
        const auto me = proc::current();
        auto ms = proc::get(me);
        if (!ms.has_value()) {
            f.x[10] = static_cast<u64>(-11); break;                          // -EAGAIN
        }
        auto s0 = ms.value();

        /* 复制用户页（**含栈**）⇒ 子进程的栈已经是副本了，
         * 不能再 `map_user_stack`：那会往同一个 `USER_STACK_BASE` 再映射一次，必然失败。 */
        auto as = proc::copy_user_pages(s0.as);
        if (!as.has_value()) {
            f.x[10] = static_cast<u64>(-12); break;                          // -ENOMEM
        }

        /* 子进程的 trap 栈：**`Trap_stack_pages` 页连续帧**，帧放在栈顶之下 272 字节。
         * （1 页不够：execve 路径实测要 ≈4560 B，见 `proc.hpp` 的说明。） */
        const auto tstack = vm::alloc_frame_run(proc::Trap_stack_pages);
        if (!tstack.has_value()) {
            proc::free_user_pages(as.value());       // ★ 刚复制出来的地址空间不能泄漏
            f.x[10] = static_cast<u64>(-12); break;
        }
        const u64 ttop     = proc::trap_stack_top(tstack.value());
        const u64 frame_va = ttop - 272;

        /* 把**当前帧**整份抄到子进程的 trap 栈上，再把 `a0` 改成 0 */
        for (lib::u64 k = 0; k < 34; ++k) {
            arch::store_u64(frame_va + k * 8, arch::load_u64(s0.frame_va + k * 8));
        }
        arch::store_u64(frame_va + 80, 0);              // a0 = 0 ⇒ 子进程从 clone 返回 0
        /* ★★ **子进程必须从 `ecall` 的**下一条**指令恢复。**
         * 陷入时硬件把 `sepc` 设成 `ecall` 自己的地址；收尾的 `f.sepc += 4` 发生在
         * 这次复制**之后**，所以父帧里的 `sepc` 还指向 `ecall`。
         * 照抄的话子进程会**把 `clone` 再执行一遍** —— 症状就是"每个进程都在 fork"、
         * 进程表被占满、所有进程都在同一个通道上发消息（M0-20 实测踩到）。 */
        arch::store_u64(frame_va + 256, f.sepc + 4);

        const auto cpid = proc::create_child(me, as.value(), s0.entry, s0.stack_top,
                                             frame_va, tstack.value().raw);
        if (cpid == proc::No_pid) {
            /* 进程表满：把刚建的地址空间与 trap 栈还回去（登记本身也失败了，没有 dtor）。 */
            proc::free_user_pages(as.value());
            vm::free_frame_run(tstack.value(), proc::Trap_stack_pages);
            f.x[10] = static_cast<u64>(-11); break;
        }

        proc::inherit_caps(me, cpid);

        const auto ent = sched::spawn(&user_entry_fn, "user");
        if (!ent.has_value()) {
            /* ★★ **不能就这么 `break`**：子进程已经登记好了（pid 槽位、地址空间、
             *   trap 栈、能力空间都建好了），直接返回会**永久**泄漏它们；
             *   更糟的是 `has_children(me)` 恒为真 ⇒ 父进程的 `wait4` 会一直空转。
             *   `abandon` 把这条路径上的东西全部收回来。 */
            proc::abandon(cpid);
            f.x[10] = static_cast<u64>(-11); break;
        }
        proc::bind(ent.value(), cpid);

        /* ★ **fd 表随 fork 一起过去**（POSIX 语义）。
         *   能力的继承已由 `inherit_caps` 做过，且**保持槽位下标**，
         *   所以复制 fd 描述符就等于让子进程拿到了同样的视图。
         *   —— 这里**不要求 `Transfer`**：那是 ADR-0012 的另一半（继承 = C2 途径 ①）。 */
        for (lib::u64 k = 0; k < proc::Max_fds; ++k) {
            const auto d = proc::fd_get(me, k);
            if (d.has_value() && d.value().used) { proc::fd_set(cpid, k, d.value()); }
        }

        f.x[10] = cpid;                                 // 父进程拿到子进程 pid
        break;
    }


    case Nr_openat: {
        /* a0 = dirfd（v1 忽略）、a1 = 路径、a2 = flags、a3 = mode */
        char path[64]{};
        read_user_cstr(a1, path, sizeof(path));

        /* ---- B2：目录 ----
         * 目录没有归档条目，所以先判断；fd 里存**目录号**而不是路径。 */
        if (fs::is_dir(path)) {
            lib::u64 did = 0;
            bool found = false;
            char dpath[fs::Cpio_max_name]{};
            for (lib::u64 k = 0; fs::dir_path(k, dpath, sizeof(dpath)); ++k) {
                if (str_eq(dpath, path)) { did = k; found = true; break; }
            }
            if (!found) { f.x[10] = static_cast<u64>(-2); break; }

            const auto me = proc::current();
            const auto minted = proc::space_of(me).create<fs::File_obj, lib::GAll,
                                                         fs::File_obj::only(fs::File_obj::R::Read)>(
                fs::Dir_marker);
            if (!minted.has_value()) { f.x[10] = static_cast<u64>(-24); break; }

            lib::u64 dfd = 0;
            for (lib::u64 k = 3; k < proc::Max_fds; ++k) {
                const auto x = proc::fd_get(me, k);
                if (x.has_value() && !x.value().used) { dfd = k; break; }
            }
            if (dfd == 0) {
                (void)proc::space_of(me).release(minted.value().id());
                f.x[10] = static_cast<u64>(-24);
                break;
            }
            proc::File_desc dd{};
            dd.used = true; dd.kind = 3; dd.object = did; dd.cap = minted.value().id();
            proc::fd_set(me, dfd, dd);
            f.x[10] = dfd;
            break;
        }

        const auto e = fs::open(path);
        if (!e.has_value()) { f.x[10] = static_cast<u64>(-2); break; }        // -ENOENT

        /* ★ **C5 在这里落地**：fd 不是内核另开的一张表项，而是**一个能力的视图** ——
         *   先铸造一个 `File` 能力，fd 只是它的编号。 */
        const auto me = proc::current();
        const auto minted = proc::space_of(me).create<fs::File_obj, lib::GAll,
                                                     fs::File_obj::only(fs::File_obj::R::Read)>(
            e.value());
        if (!minted.has_value()) { f.x[10] = static_cast<u64>(-24); break; }  // -EMFILE

        lib::u64 fd = 0;
        for (lib::u64 k = 3; k < proc::Max_fds; ++k) {                        // 0/1/2 留给标准流
            const auto d = proc::fd_get(me, k);
            if (d.has_value() && !d.value().used) { fd = k; break; }
        }
        if (fd == 0) {
            (void)proc::space_of(me).release(minted.value().id());
            f.x[10] = static_cast<u64>(-24);
            break;
        }
        proc::File_desc d{};
        d.used = true; d.kind = 1; d.object = e.value(); d.cap = minted.value().id();
        proc::fd_set(me, fd, d);
        f.x[10] = fd;
        break;
    }
    case Nr_read: {
        /* a0 = fd、a1 = buf、a2 = count */
        const auto me = proc::current();
        const auto d = proc::fd_get(me, a0);
        if (!d.has_value() || !d.value().used) { f.x[10] = static_cast<u64>(-9); break; }  // -EBADF

        lib::u8 buf[128]{};
        const lib::u64 want = (a2 < sizeof(buf)) ? a2 : sizeof(buf);

        if (d.value().kind == 2) {                                            // 管道端
            if (!proc::space_of(me).usable_raw(d.value().cap, cap::Kind::Channel,
                                              static_cast<lib::u16>(ipc::Channel::R::Recv),
                                              lib::GAll.mask)) {
                f.x[10] = static_cast<u64>(-9); break;                        // -EBADF
            }
            const auto r = ipc::pipe_read(static_cast<lib::usize>(d.value().object), buf,
                                          static_cast<lib::usize>(want));
            if (!r.has_value()) { f.x[10] = static_cast<u64>(-5); break; }
            if (r.value() > 0) { arch::copy_to_user(a1, buf, r.value()); }
            f.x[10] = r.value();
            break;
        }

        /* 文件：**运行期**再检查一次能力（fd 层擦掉了编译期类型） */
        if (!proc::space_of(me).usable_raw(d.value().cap, cap::Kind::File,
                                          static_cast<lib::u16>(fs::File_obj::R::Read),
                                          lib::GAll.mask)) {
            f.x[10] = static_cast<u64>(-9); break;                            // -EBADF
        }
        const auto r = fs::read_at(d.value().object, d.value().offset, buf,
                                   static_cast<lib::usize>(want));
        if (!r.has_value()) { f.x[10] = static_cast<u64>(-5); break; }        // -EIO

        if (r.value() > 0) {
            arch::copy_to_user(a1, buf, r.value());
            auto nd = d.value();
            nd.offset += r.value();
            proc::fd_set(me, a0, nd);
        }
        f.x[10] = r.value();
        break;
    }
    case Nr_pipe2: {
        /* `pipe2(fds, flags)` —— `fds` 是用户内存里的 int[2]。
         * v1 忽略 flags（没有 O_NONBLOCK / O_CLOEXEC 的语义）。 */
        const auto me = proc::current();
        const auto ends = ipc::create_pipe(proc::space_of(me));
        if (!ends.has_value()) { f.x[10] = static_cast<u64>(-24); break; }   // -EMFILE

        lib::u64 fd_r = 0, fd_w = 0;
        for (lib::u64 k = 3; k < proc::Max_fds && (fd_r == 0 || fd_w == 0); ++k) {
            const auto d = proc::fd_get(me, k);
            if (d.has_value() && !d.value().used) {
                if (fd_r == 0) { fd_r = k; } else { fd_w = k; }
            }
        }
        if (fd_r == 0 || fd_w == 0) { f.x[10] = static_cast<u64>(-24); break; }

        /* 读端 = `recv` 那一边；写端 = `send` 那一边（管道是**单向**通道） */
        proc::File_desc dr{};
        dr.used = true; dr.kind = 2; dr.cap = ends.value().recv.id();
        dr.object = ipc::channel_of_slot(proc::space_of(me), ends.value().recv.id());
        proc::fd_set(me, fd_r, dr);

        proc::File_desc dw{};
        dw.used = true; dw.kind = 2; dw.cap = ends.value().send.id();
        dw.object = dr.object;                       // 两端指向**同一个**通道
        proc::fd_set(me, fd_w, dw);

        const lib::u32 pair[2] = { static_cast<lib::u32>(fd_r), static_cast<lib::u32>(fd_w) };
        arch::copy_to_user(a0, pair, sizeof(pair));
        f.x[10] = 0;
        break;
    }
    case Nr_socketpair: {
        /* socketpair(domain, type, protocol, sv[2]) —— v1 忽略前三个参数 */
        const auto me = proc::current();
        const auto ends = ipc::create_socketpair(proc::space_of(me));
        if (!ends.has_value()) { f.x[10] = static_cast<u64>(-24); break; }    // -EMFILE

        lib::u64 fd_a = 0, fd_b = 0;
        for (lib::u64 k = 3; k < proc::Max_fds && (fd_a == 0 || fd_b == 0); ++k) {
            const auto d = proc::fd_get(me, k);
            if (d.has_value() && !d.value().used) {
                if (fd_a == 0) { fd_a = k; } else { fd_b = k; }
            }
        }
        if (fd_a == 0 || fd_b == 0) { f.x[10] = static_cast<u64>(-24); break; }

        const lib::u64 ch = ipc::channel_of_slot(proc::space_of(me), ends.value().a.id());
        proc::File_desc da{};
        da.used = true; da.kind = 2; da.object = ch; da.cap = ends.value().a.id();
        proc::fd_set(me, fd_a, da);
        proc::File_desc db{};
        db.used = true; db.kind = 2; db.object = ch; db.cap = ends.value().b.id();
        proc::fd_set(me, fd_b, db);

        const lib::u32 sv[2] = { static_cast<lib::u32>(fd_a), static_cast<lib::u32>(fd_b) };
        arch::copy_to_user(a3, sv, sizeof(sv));
        f.x[10] = 0;
        break;
    }
    case Nr_sendmsg: {
        /* sendmsg(sockfd, msghdr*, flags) —— v1 只认第一个 iovec 与一个 SCM_RIGHTS fd */
        const auto me = proc::current();
        const auto d = proc::fd_get(me, a0);
        if (!d.has_value() || !d.value().used || d.value().kind != 2) {
            f.x[10] = static_cast<u64>(-9); break;                           // -EBADF
        }

        lib::u8 hdr[56]{};
        arch::copy_from_user(hdr, a1, sizeof(hdr));
        const lib::u64 iov_ptr = rd_le64(hdr + 16);
        const lib::u64 iov_cnt = rd_le64(hdr + 24);
        const lib::u64 ctl_ptr = rd_le64(hdr + 32);
        const lib::u64 ctl_len = rd_le64(hdr + 40);

        ipc::Message msg{};
        if (iov_cnt > 0 && iov_ptr != 0) {
            lib::u8 iov[16]{};
            arch::copy_from_user(iov, iov_ptr, sizeof(iov));
            const lib::u64 base = rd_le64(iov + 0);
            const lib::u64 len  = rd_le64(iov + 8);
            const lib::u64 n = (len < 16) ? len : 16;
            lib::u8 tmp[16]{};
            arch::copy_from_user(tmp, base, n);
            msg.w0 = rd_le64(tmp);
            if (n > 8) { msg.w1 = rd_le64(tmp + 8); }
        }

        /* SCM_RIGHTS：`cmsghdr { size_t len; int level; int type; }` + int fd[] */
        if (ctl_len >= 20 && ctl_ptr != 0) {
            lib::u8 ctl[32]{};
            arch::copy_from_user(ctl, ctl_ptr, sizeof(ctl));
            if (rd_le64(ctl + 0) >= 20 && rd_le32(ctl + 8) == 1 /*SOL_SOCKET*/ &&
                rd_le32(ctl + 12) == 1 /*SCM_RIGHTS*/) {
                const lib::u32 fd = rd_le32(ctl + 16);
                const auto pd = proc::fd_get(me, fd);
                if (!pd.has_value() || !pd.value().used) {
                    f.x[10] = static_cast<u64>(-9); break;                   // -EBADF
                }
                /* **复制**一份再送 —— POSIX 的 `SCM_RIGHTS` 是复制语义
                 *（发送方保留自己的 fd）。`ipc::send_at` 会消耗送出去的那一份。 */
                const auto copy = proc::space_of(me).duplicate_slot(pd.value().cap);
                if (!copy.has_value()) { f.x[10] = static_cast<u64>(-9); break; }
                msg.has_cap = true;
                msg.cap = copy.value();
            }
        }

        const auto r = ipc::send_at(proc::space_of(me), d.value().cap, msg);
        if (!r.has_value()) {
        }
        if (!r.has_value()) {
        }
        f.x[10] = r.has_value() ? msg.w0 : static_cast<u64>(-11);            // -EAGAIN
        break;
    }
    case Nr_recvmsg: {
        /* recvmsg(sockfd, msghdr*, flags) */
        const auto me = proc::current();
        const auto d = proc::fd_get(me, a0);
        if (!d.has_value() || !d.value().used || d.value().kind != 2) {
            f.x[10] = static_cast<u64>(-9); break;                           // -EBADF
        }
        const auto r = ipc::recv_at(proc::space_of(me), d.value().cap);
        if (!r.has_value()) { f.x[10] = static_cast<u64>(-11); break; }      // -EAGAIN

        lib::u8 hdr[56]{};
        arch::copy_from_user(hdr, a1, sizeof(hdr));
        const lib::u64 iov_ptr = rd_le64(hdr + 16);
        const lib::u64 iov_cnt = rd_le64(hdr + 24);
        const lib::u64 ctl_ptr = rd_le64(hdr + 32);

        if (iov_cnt > 0 && iov_ptr != 0) {
            lib::u8 iov[16]{};
            arch::copy_from_user(iov, iov_ptr, sizeof(iov));
            lib::u8 tmp[16]{};
            wr_le64(tmp + 0, r.value().w0);
            wr_le64(tmp + 8, r.value().w1);
            arch::copy_to_user(rd_le64(iov + 0), tmp, 16);
        }

        /* 收到能力 ⇒ 在**接收方**的 fd 表里装一个新 fd —— 这就是 fd 传递 */
        if (r.value().has_cap && ctl_ptr != 0) {
            lib::u64 fd = 0;
            for (lib::u64 k = 3; k < proc::Max_fds; ++k) {
                const auto x = proc::fd_get(me, k);
                if (x.has_value() && !x.value().used) { fd = k; break; }
            }
            if (fd == 0) { f.x[10] = static_cast<u64>(-24); break; }         // -EMFILE

            proc::File_desc nd{};
            nd.used = true;
            nd.kind = (r.value().cap_kind == cap::Kind::File) ? 1 : 2;
            nd.object = r.value().cap_object;
            nd.cap = r.value().cap;
            proc::fd_set(me, fd, nd);

            lib::u8 ctl[20]{};
            wr_le64(ctl + 0, 20);
            wr_le32(ctl + 8, 1);                    // SOL_SOCKET
            wr_le32(ctl + 12, 1);                   // SCM_RIGHTS
            wr_le32(ctl + 16, static_cast<lib::u32>(fd));
            arch::copy_to_user(ctl_ptr, ctl, sizeof(ctl));
        }
        f.x[10] = r.value().w0;
        break;
    }
    case Nr_sched_yield:
        /* 主动让出。v1 的阻塞式原语（`recvmsg` 空队列）返回 `-EAGAIN`，
         * 所以要"等"就得让出后重试 —— 这正是 `sched_yield` 的用处。 */
        sched::yield();
        f.x[10] = 0;
        break;
    case Nr_kill: {
        /* kill(pid, sig) —— **过能力**。S5.3 第 647 行：
         * "`pid` 只在该调用者已持有的 `Cap<Process>` 中解析；非子进程 → `ESRCH`" */
        const auto me = proc::current();
        const auto target = static_cast<proc::Pid>(a0);
        const auto sig = static_cast<lib::u32>(a1);
        if (sig == 0 || sig >= proc::Nsig) { f.x[10] = static_cast<u64>(-22); break; }  // -EINVAL

        lib::Slot_id cap{};
        if (target == me) {
            const auto c = proc::self_signal_cap(me);
            if (!c.has_value()) { f.x[10] = static_cast<u64>(-3); break; }               // -ESRCH
            cap = c.value();
        } else {
            if (proc::find_child(me, target) == proc::No_pid) {
                f.x[10] = static_cast<u64>(-3); break;                                  // -ESRCH
            }
            const auto c = proc::signal_cap_for_child(me, target);
            if (!c.has_value()) { f.x[10] = static_cast<u64>(-3); break; }
            cap = c.value();
        }
        /* ★ **运行期**检查：必须真的持有带 `Signal` 的 `Cap<Process>`（C1） */
        if (!proc::space_of(me).usable_raw(cap, cap::Kind::Process,
                                           static_cast<lib::u16>(proc::Process_obj::R::Signal),
                                           lib::GAll.mask)) {
            f.x[10] = static_cast<u64>(-1); break;                                      // -EPERM
        }
        if (!proc::raise_signal(target, sig)) { f.x[10] = static_cast<u64>(-3); break; }
        f.x[10] = 0;
        break;
    }
    case Nr_rt_sigaction: {
        /* rt_sigaction(sig, act*, oldact*, sigsetsize) */
        const auto sig = static_cast<lib::u32>(a0);
        if (sig == 0 || sig >= proc::Nsig || proc::sig_uncatchable(sig)) {
            f.x[10] = static_cast<u64>(-22); break;                                     // -EINVAL
        }
        const auto me = proc::current();
        lib::u64 oh = 0, orr = 0;
        proc::handler_of(me, sig, oh, orr);

        if (a2 != 0) {                                    // 回写旧动作
            lib::u8 ob[32]{};
            wr_le64(ob + 0, oh);
            wr_le64(ob + 8, 0);                           // sa_mask
            wr_le32(ob + 16, 0);                          // sa_flags
            wr_le64(ob + 24, orr);                        // sa_restorer
            arch::copy_to_user(a2, ob, sizeof(ob));
        }
        if (a1 != 0) {
            lib::u8 nb[32]{};
            arch::copy_from_user(nb, a1, sizeof(nb));
            /* riscv64 走 asm-generic 的**非** `__ARCH_HAS_SA_RESTORER` 布局：
             *   handler@0, sa_mask@8, sa_flags@16, sa_restorer@24
             * ⚠️ 这一条**未取得 riscv64 的一手确认**（见 A8 类的做法），记在 V13 记录里。 */
            proc::set_handler(me, sig, rd_le64(nb + 0), rd_le64(nb + 24));
        }
        f.x[10] = 0;
        break;
    }
    case Nr_rt_sigprocmask: {
        /* rt_sigprocmask(how, set*, oldset*, sigsetsize) */
        const auto me = proc::current();
        const lib::u32 old = proc::blocked_of(me);
        lib::u32 set = 0;
        if (a1 != 0) {
            lib::u8 sb[8]{};
            arch::copy_from_user(sb, a1, sizeof(sb));
            set = rd_le32(sb);
        }
        proc::set_blocked(me, set, static_cast<lib::u32>(a0));
        if (a2 != 0) {
            lib::u8 ob[8]{};
            wr_le32(ob, old);
            arch::copy_to_user(a2, ob, sizeof(ob));
        }
        f.x[10] = 0;
        break;
    }
    case Nr_rt_sigreturn: {
        /* ★ **信号返回的唯一路径**（S5.3 第 633 行原文）。
         *   恢复的上下文**就是一个 `Trap_frame`**（272 字节），所以这里只是整份抄回去 ——
         *   不需要任何地址换算，也没有第二套布局要维护。 */
        lib::u8 ctx[272]{};
        arch::copy_from_user(ctx, f.x[2], sizeof(ctx));      // 从**用户栈**读
        for (lib::u64 i = 0; i < 32; ++i) { f.x[i] = rd_le64(ctx + i * 8); }
        f.sepc    = rd_le64(ctx + 256);
        f.sstatus = rd_le64(ctx + 264);
        return;                                              // **不推进 sepc**
    }
    case Nr_getdents64: {
        /* getdents64(fd, buf, len) —— 目录项按 `linux_dirent64` 写出 */
        const auto me = proc::current();
        const auto d = proc::fd_get(me, a0);
        if (!d.has_value() || !d.value().used || d.value().kind != 3) {
            f.x[10] = static_cast<u64>(-9); break;                           // -EBADF
        }
        char dpath[fs::Cpio_max_name]{};
        if (!fs::dir_path(d.value().object, dpath, sizeof(dpath))) {
            f.x[10] = static_cast<u64>(-9); break;
        }

        lib::u8 out[512]{};
        lib::u64 used = 0;
        lib::u64 cursor = d.value().offset;
        for (;;) {
            const auto it = fs::dir_item(dpath, cursor);
            if (!it.valid) { break; }
            lib::u64 nlen = 0;
            while (nlen < fs::Cpio_max_name && it.name[nlen] != 0) { ++nlen; }
            const lib::u64 reclen = (19 + nlen + 1 + 7) & ~static_cast<lib::u64>(7);
            if (used + reclen > a2 || used + reclen > sizeof(out)) { break; }

            lib::u8 rec[300]{};
            wr_le64(rec + 0, cursor + 1);                    // d_ino
            wr_le64(rec + 8, cursor + 1);                    // d_off
            rec[16] = static_cast<lib::u8>(reclen & 0xFF);   // d_reclen（小端 16 位）
            rec[17] = static_cast<lib::u8>((reclen >> 8) & 0xFF);
            rec[18] = it.is_dir ? 4 : 8;                     // DT_DIR / DT_REG
            for (lib::u64 k = 0; k < nlen; ++k) {
                rec[19 + k] = static_cast<lib::u8>(it.name[k]);
            }
            for (lib::u64 k = 0; k < reclen; ++k) { out[used + k] = rec[k]; }
            used += reclen;
            ++cursor;
        }
        if (used > 0) { arch::copy_to_user(a1, out, used); }
        {
            auto nd = d.value();
            nd.offset = cursor;
            proc::fd_set(me, a0, nd);
        }
        f.x[10] = used;
        break;
    }
    case Nr_newfstatat: {
        /* newfstatat(dirfd, path, statbuf, flags) —— v1 只填 mode/size/ino，
         * 其余留 0（`struct stat` 布局按 asm-generic）。 */
        char path[64]{};
        read_user_cstr(a1, path, sizeof(path));
        if (a2 == 0) { f.x[10] = static_cast<u64>(-14); break; }             // -EFAULT

        const bool dir = fs::is_dir(path);
        if (!dir && !fs::open(path).has_value()) {
            f.x[10] = static_cast<u64>(-2); break;                           // -ENOENT
        }
        lib::u8 st[128]{};
        wr_le32(st + 16, dir ? 0x41EDu : 0x81A4u);                           // 040755 / 0100644
        wr_le32(st + 20, 1);                                                 // st_nlink
        if (!dir) {
            const auto e = fs::open(path);
            wr_le64(st + 8, e.value());                                      // st_ino
            const auto sz = fs::size_of(e.value());
            wr_le64(st + 48, sz.has_value() ? sz.value() : 0);               // st_size
        }
        arch::copy_to_user(a2, st, sizeof(st));
        f.x[10] = 0;
        break;
    }
    case Nr_close: {
        const auto me = proc::current();
        const auto d = proc::fd_get(me, a0);
        if (!d.has_value() || !d.value().used || a0 < 3) {
            f.x[10] = static_cast<u64>(-9); break;                            // -EBADF
        }
        (void)proc::space_of(me).release(d.value().cap);   // **close = 释放能力**

        /* 若是管道/套接字端，且**没有别的 fd** 还指着同一个通道，就回收通道。
         * （v1 的两端各占一个 fd，所以扫一遍 fd 表即可 —— 这就是引用计数。） */
        if (d.value().kind == 2) {
            const lib::u64 ch = d.value().object;
            bool still = false;
            for (lib::u64 k = 0; k < proc::Max_fds; ++k) {
                if (k == a0) { continue; }
                const auto x = proc::fd_get(me, k);
                if (x.has_value() && x.value().used && x.value().kind == 2 &&
                    x.value().object == ch) { still = true; break; }
            }
            if (!still) { ipc::release(static_cast<lib::usize>(ch)); }
        }
        proc::fd_set(me, a0, proc::File_desc{});          // used = false
        f.x[10] = 0;
        break;
    }
    case Nr_wait4: {
        const auto me = proc::current();
        for (;;) {
            const auto z = proc::find_zombie_child(me);
            if (z.has_value()) {
                /* ★ POSIX 的 wait 状态统一由 `exit_status_of` 给出：
                 *   正常退出 ⇒ 码在 8..15 位；**被信号杀死 ⇒ 低 7 位是信号号**（WIFSIGNALED）。 */
                const u64 code = proc::exit_status_of(z.value());
                if (a1 != 0) {
                    const lib::u8 st[4] = { static_cast<lib::u8>(code & 0xFF),
                                            static_cast<lib::u8>((code >> 8) & 0xFF), 0, 0 };
                    arch::copy_to_user(a1, st, 4);
                }
                proc::reap(z.value());
                f.x[10] = z.value();
                break;
            }
            if (!proc::has_children(me)) { f.x[10] = static_cast<u64>(-10); break; }  // -ECHILD
            sched::yield();                         // v1 的"阻塞"：让出，稍后再看
        }
        break;
    }
    case Nr_exit:
        g_exited = true;
        g_exit_code = a0;
        proc::mark_zombie(proc::current(), a0);     // 让父进程的 wait4 能看到
        lib::kprintf("[m0] user: exit(%u), ecalls=%u, exceptions=%u\n",
                     static_cast<unsigned long>(a0),
                     static_cast<unsigned long>(arch::ecall_count()),
                     static_cast<unsigned long>(arch::exception_count()));
        sched::exit_current();              // **不返回**
        break;
    default:
        lib::kprintf("[m0] user: ENOSYS nr=%u\n", static_cast<unsigned long>(nr));
        f.x[10] = static_cast<u64>(-38);    // ENOSYS
        break;
    }

    /* `ecall` 是 4 字节指令：不推进 `sepc` 就会原地打转 */
    f.sepc += 4;

    /* ★ **信号的唯一投递点**：系统调用的收尾，且在**所有 `f.x[…]` 写入之后**。
     *
     * 为什么不能放在调度切换钩子里（M0-17 实测踩到）：被投递的进程当时**正停在系统调用中间**，
     * 它被换回来后会**继续跑完收尾**，那里写 `f.x[10] = <返回值>` —— 把刚设好的
     * `a0 = 信号号` 覆盖掉。症状是处理器收到的信号号变成系统调用的返回值（实测为 0）。
     *
     * 放这里就同时覆盖两种情况：自送信号（同一次系统调用内），
     * 以及被别的进程在挂起期间杀掉（它下次从系统调用返回时在此投递）。 */
    if (!deliver_signal(proc::current())) {
        sched::exit_current();          // **不返回**
    }
}

bool exit_happened() noexcept { return g_exited; }
lib::u64 last_exit_code() noexcept { return g_exit_code; }

/* 切换执行体时：**只有真的换了地址空间才动 `satp`**。
 * （每次系统调用都 `sfence.vma` 太贵，而且没必要。） */
void switch_to_process(tcb::Id next) noexcept
{
    /* 目标执行体绑定的 pid（内核实体没有 pid ⇒ `No_pid` ⇒ 不动 `satp`） */
    const auto pid = static_cast<proc::Pid>(tcb::user_data(next));
    const auto snap = proc::get(pid);
    if (!snap.has_value()) { return; }

    if (vm::user_space_root() == snap.value().as.root.raw) { return; }   // 没变就不动
    vm::install_user_space(snap.value().as);
}

void user_entry_fn() noexcept
{
    const auto pid = proc::current();
    const auto snap = proc::get(pid);
    if (!snap.has_value()) { return; }
    vm::install_user_space(snap.value().as);
    arch::arch_enter_user(snap.value().frame_va);   // **不返回**
}

} // namespace kernel::syscall
