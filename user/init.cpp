/** @brief V10 的验收程序（@see docs/v1/现状报告.md）：fork + exec + wait 全链路，本文件就是 `/init`。
 *          init ──clone()──┬── 父：wait 收尸，打印子进程的退出码
 *                          └── 子：execve("/bin/echo") -> echo 打印后以 7 退出；父打印 `code=7`
 *          就是全链路的证据（clone 复制了地址空间、execve 换掉了程序、wait 把退出码传了回来）。
 * @resp    跑完用户态的全部判据（内存、文件、信号、fd 传递、busybox、重定向、argv 边界），把
 *          `/bin/b3`、`/bin/fault`、`/bin/busybox` 各自 fork+exec 起来收退出码，最后跑 v14c_tests()。
 * @nonresp 不判语义细节（那是 `/bin/b3` 与 `/bin/fault` 的事），也不做门禁判定 —— 它只打证据行。
 * @onfail  任何一步失败就打印带 FAIL 的行并以对应的小整数退出码结束。 */
#include "sys.hpp"


struct Iovec { u64 base; u64 len; };
struct Msghdr {
    u64 name; u32 namelen; u32 pad0;
    u64 iov; u64 iovlen;
    u64 control; u64 controllen;
    u32 flags; u32 pad1;
};
static_assert(sizeof(Iovec) == 16, "iovec 必须 16 字节");
static_assert(sizeof(Msghdr) == 56, "msghdr 必须 56 字节");
// 用户处理器：内核把信号号放在 `a0` 上调用它（下面的 `on_usr2` 与后面的 `on_usr1` 都是这个约定）。
// @brief SIGUSR2 的处理器：打印收到的信号号（证明"信号帧被投递 + 处理器被执行"）。
// @param[in] s 信号号（内核按约定放在 `a0`）。
// @post  返回不需要用户侧蹦床：内核把 `ra` 设成自己的蹦床页
//        （`usr::Rt_sigreturn_trampoline`，内容是 `addi a7,zero,139; ecall`），由它发起返回。
// @note  这与真实 musl 的情形一致 —— 它的 `__libc_sigaction` 根本不传 `sa_restorer`。
extern "C" void on_usr2(int s) noexcept
{
    usr::write_str("sig3: handler ran, sig=");
    usr::write_num(static_cast<u64>(s));
    usr::write_str("\n");
}
// @brief 从字节流里读小端的 u32（直接调 syscall 时没有 libc 的 helper 可借）。
inline u32 rd32(const u8* p) noexcept
{
    return static_cast<u32>(p[0]) | (static_cast<u32>(p[1]) << 8) |
           (static_cast<u32>(p[2]) << 16) | (static_cast<u32>(p[3]) << 24);
}
// `memset`/`memcpy` 已抽到 `user/rt.cpp`（所有用户程序共享），本文件不再自带一份。
// 原因写在那个文件的模块头里：`-nostdlib` 下编译器仍会为零初始化与结构体复制自发调用这两个符号。

// @brief 信号的三条场景：默认动作杀死子进程、SIG_IGN 存活、处理器 + 内核蹦床返回后继续跑。
// @note  单独成一个外部链接的函数（而不是内联进 `_start`）：M0-17 实测，内联在同一函数里时整块会被
//        优化器删掉 —— 而块里明明有 `asm volatile`；外部链接就不给优化器这个机会。
extern "C" void signal_tests() noexcept
{
    // ---- 信号三种场景（V13/A1：默认动作 / SIG_IGN / 处理器 + 蹦床返回；@see docs/v1/现状报告.md）----
    {
        // 场景 1：默认动作 —— SIGTERM 应当直接杀掉一个死循环的子进程。
        {
            const i64 kid = usr::sys0(usr::Nr_clone);
            if (kid == 0) { for (;;) { (void)usr::sys0(usr::Nr_sched_yield); } }
// 发 SIGTERM 之前不给子进程任何机会：默认动作应当当场生效（它那个死循环不会自己结束）。
            (void)usr::sys3(usr::Nr_kill, static_cast<u64>(kid), usr::SIGTERM, 0);
            u64 st = 0;
            const i64 got = usr::sys4(usr::Nr_wait4, static_cast<u64>(kid),
                                      reinterpret_cast<u64>(&st), 0, 0);
            usr::write_str("sig1: reaped="); usr::write_num(static_cast<u64>(got));
            usr::write_str(" status="); usr::write_num(st);
            usr::write_str(st == usr::SIGTERM ? " -> KILLED BY SIGTERM\n" : " -> WRONG\n");
        }
// 场景 2 反着来：处理器设成 SIG_IGN，子进程必须活下来（wait 状态 0）—— 否则"忽略了也没用"。
        // 场景 2：SIG_IGN —— 子进程忽略 SIGUSR1，然后必须活下来。
        {
            const i64 kid = usr::sys0(usr::Nr_clone);
            if (kid == 0) {
                usr::Ksigaction sa{};
                sa.handler = usr::SIG_IGN;
                (void)usr::sys4(usr::Nr_rt_sigaction, usr::SIGUSR1,
                                reinterpret_cast<u64>(&sa), 0, usr::Sigset_size);
                for (int i = 0; i < 6; ++i) { (void)usr::sys0(usr::Nr_sched_yield); }
                usr::write_str("sig2: child survived SIG_IGN\n");
                (void)usr::sys1(usr::Nr_exit, 0);
            }
            for (int i = 0; i < 3; ++i) { (void)usr::sys0(usr::Nr_sched_yield); }
            (void)usr::sys3(usr::Nr_kill, static_cast<u64>(kid), usr::SIGUSR1, 0);
            u64 st = 0;
            (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid), reinterpret_cast<u64>(&st), 0, 0);
            usr::write_str("sig2: parent reaped, status="); usr::write_num(st);
            usr::write_str(st == 0 ? " -> SURVIVED\n" : " -> WRONG\n");
        }
// 场景 3 是信号返回的唯一路径：处理器 `ret` 之后必须经由内核蹦床页的 `rt_sigreturn` 回到用户态。
        // 场景 3：处理器 + 内核蹦床 + rt_sigreturn —— 信号返回的唯一路径。
// 用户侧不提供蹦床（真实 musl 就是这样）：内核把 `ra` 设成它自己的蹦床页，
// 处理器 `ret` 之后由那两条指令发起 `rt_sigreturn`。
// 内核若没映射蹦床页、或把 `ra` 设成别的东西，这里就会崩在未映射地址上。
// 判据是后面那行 "child continued AFTER the handler" 能打印出来（崩了就永远到不了那里）。
        {
            const i64 kid = usr::sys0(usr::Nr_clone);
            if (kid == 0) {
                usr::Ksigaction sa{};
                sa.handler = reinterpret_cast<u64>(&on_usr2);
                (void)usr::sys4(usr::Nr_rt_sigaction, usr::SIGUSR2,
                                reinterpret_cast<u64>(&sa), 0, usr::Sigset_size);
                for (int i = 0; i < 10; ++i) { (void)usr::sys0(usr::Nr_sched_yield); }
                usr::write_str("sig3: child continued AFTER the handler\n");
                (void)usr::sys1(usr::Nr_exit, 0);
            }
            for (int i = 0; i < 4; ++i) { (void)usr::sys0(usr::Nr_sched_yield); }
            (void)usr::sys3(usr::Nr_kill, static_cast<u64>(kid), usr::SIGUSR2, 0);
            u64 st = 0;
            (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid), reinterpret_cast<u64>(&st), 0, 0);
            usr::write_str("sig3: status="); usr::write_num(st); usr::write_str("\n");
        }
    }
}
// 与 signal_tests 分成两个函数：这一段判"新补的那一层"，而它启动得很晚（chdir 会改 cwd）。
// ---- 第三波：六条系统调用 + 信号 ABI + SIGPIPE + 通道上限 ----
// 每条判据都只在成立时打一个 `T22-OK-*` 标记，`make test` 逐条 grep 它们；
// 失败时打 `MISS`/`BAD` 字样并把实测到的数打出来，便于从日志直接定位。
// 标记"只在成立时打"是有意的：失败信息里绝不能出现标记本身，否则门禁的 grep 会被自己的
// 失败信息喂饱，那条门禁就永远红不了（等于没判）。
// 与 `signal_tests` 分开还有一个原因：它启动得很晚，`chdir` 会改 cwd，前面的判据不能被它影响。

// @brief SIGUSR1 的处理器：什么都不做，只证明"信号帧被投递、处理器被执行、返回地址接到了蹦床页上"。
// @post  打印一行带 `T22-OK-TRAMPOLINE` 标记的日志（门禁 grep 它）。
extern "C" void on_usr1(int s) noexcept
{
    usr::write_str("t22: handler ran, sig=");
    usr::write_num(static_cast<u64>(s));
    usr::write_str(" -> T22-OK-TRAMPOLINE\n");
}
// @brief 第三波的判据集：信号 ABI、tkill、SIGPIPE、通道上限、目录面、renameat2、mprotect、shell 特性（@see docs/abi/riscv64-syscalls.tsv）。
extern "C" void v14c_tests() noexcept
{
    const u64 me = static_cast<u64>(usr::sys0(usr::Nr_getpid));
// 每一节的标记都只在成立时打印；整段不做汇总判据，逐条由 `make test` 的 grep 承担。
    // ---- ① 信号 ABI：按 musl 的内核结构读，且 `sa_flags` 回读得到 ----
// 旧实现按 `{handler@0, sa_mask@8, sa_flags@16, sa_restorer@24}` 读，于是 flags 落在了掩码中段
// （恒 0）。这条判据把 flags 置一个可辨识的值再回读：偏移读错了就不可能相等。
// 顺带钉住两条：`old.handler` 也必须回读得到；`sigsetsize` 不为 8 必须回 -EINVAL。
// 判据是那两行 `T22-OK-SAFLAGS` 与 `T22-OK-SIGSETSIZE`。
    {
        usr::Ksigaction sa{};
        sa.handler = reinterpret_cast<u64>(&on_usr1);
        sa.flags = usr::SA_NODEFER;
        const i64 rc = usr::sys4(usr::Nr_rt_sigaction, usr::SIGUSR1,
                                 reinterpret_cast<u64>(&sa), 0, usr::Sigset_size);
        usr::Ksigaction old{};
        const i64 rb = usr::sys4(usr::Nr_rt_sigaction, usr::SIGUSR1, 0,
                                 reinterpret_cast<u64>(&old), usr::Sigset_size);
        usr::write_str("t22: rt_sigaction rc=");
        usr::write_num(static_cast<u64>(rc));
        usr::write_str(" old.flags=");
        usr::write_hex(old.flags);
        usr::write_str(" old.handler=");
        usr::write_hex(old.handler);
        usr::write_str("\n");
        const bool ok = (rc == 0) && (rb == 0)
                        && (old.handler == reinterpret_cast<u64>(&on_usr1))
                        && (old.flags == usr::SA_NODEFER);
        usr::write_str(ok ? "t22: T22-OK-SAFLAGS\n" : "t22: MISS saflags\n");

        // sigsetsize 不为 8 必须回 -EINVAL（Linux 同样校验；不校验就等于接受任意布局）。
        const i64 bad = usr::sys4(usr::Nr_rt_sigaction, usr::SIGUSR1, 0, 0, 4);
        usr::write_str(bad == -22 ? "t22: T22-OK-SIGSETSIZE\n" : "t22: MISS sigsetsize\n");
    }

    // ---- ② 内核蹦床：处理器必须能返回 ----
// 用户侧不提供蹦床（真实 musl 就是这样：它的内核结构里没有 `sa_restorer`）。
// 处理器打完标记、`ret` 之后落到内核映射的蹦床页（`addi a7,zero,139; ecall`），由它发起 `rt_sigreturn`。
// 内核没映射那一页、或 `ra` 设成别的东西，这里就会崩在未映射地址 —— 后面那行 `AFTER` 不会出现，
// 所以判据就是 `T22-OK-AFTER-HANDLER` 那一行在不在。
// 同一段还把失败路径钉住：tid=0 回 -ESRCH、信号号非法回 -EINVAL。
    {
        const i64 tk = usr::sys2(usr::Nr_tkill, me, usr::SIGUSR1);
        usr::write_str("t22: tkill(self,USR1)=");
        usr::write_num(static_cast<u64>(tk));
        usr::write_str("\n");
        usr::write_str(tk == 0 ? "t22: T22-OK-TKILL\n" : "t22: MISS tkill\n");
        usr::write_str("t22: T22-OK-AFTER-HANDLER\n");
        // 失败路径：tid=0 回 -ESRCH；信号号非法回 `-EINVAL`。
        const i64 e1 = usr::sys2(usr::Nr_tkill, 0, usr::SIGUSR1);
        const i64 e2 = usr::sys2(usr::Nr_tkill, me, 999);
        usr::write_str("t22: tkill 失败路径 esrch=");
        usr::write_num(static_cast<u64>(e1));
        usr::write_str(" einval=");
        usr::write_num(static_cast<u64>(e2));
        usr::write_str("\n");
        usr::write_str((e1 == -3 && e2 == -22) ? "t22: T22-OK-TKILL-ERRNO\n"
                                               : "t22: MISS tkill-errno\n");
    }

    // ---- ③ SIGPIPE：向无读者的管道写会投 SIGPIPE，默认动作终止 ----
// 缺这一条的时候，"写进一个没人读的管道"会静默成功（数据掉进黑洞），
// `a | true` 这类命令行会看起来一切正常。
// 判据是 wait 状态正好等于 SIGPIPE，而不是某个退出码。
    {
        const i64 kid = usr::sys0(usr::Nr_clone);
        if (kid == 0) {
            u32 p[2] = { 0, 0 };
            if (usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(p), 0) != 0) {
                usr::write_str("t22: MISS pipe2(sigpipe)\n");
                (void)usr::sys1(usr::Nr_exit_group, 21);
            }
            (void)usr::sys1(usr::Nr_close, static_cast<u64>(p[0]));   // 关掉唯一的读者
            static const char z[] = "z";
            (void)usr::sys3(usr::Nr_write, static_cast<u64>(p[1]),
                            reinterpret_cast<u64>(z), 1);
            // 到不了这里：默认动作是终止。到了就说明 SIGPIPE 没投。
            usr::write_str("t22: BAD write 到无读者管道竟然返回了\n");
            (void)usr::sys1(usr::Nr_exit_group, 22);
        }
        u64 st = 0;
        (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid),
                        reinterpret_cast<u64>(&st), 0, 0);
        usr::write_str("t22: SIGPIPE 默认动作 wait 状态=");
        usr::write_num(st);
        usr::write_str("\n");
        usr::write_str(st == usr::SIGPIPE ? "t22: T22-OK-SIGPIPE\n" : "t22: MISS sigpipe\n");
    }

    // ---- ④ 忽略 SIGPIPE 之后必须回 `-EPIPE`（不是回 0 假装写成功）----
    {
        const i64 kid = usr::sys0(usr::Nr_clone);
        if (kid == 0) {
            usr::Ksigaction ig{};
            ig.handler = usr::SIG_IGN;
            (void)usr::sys4(usr::Nr_rt_sigaction, usr::SIGPIPE,
                            reinterpret_cast<u64>(&ig), 0, usr::Sigset_size);
            u32 p[2] = { 0, 0 };
            (void)usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(p), 0);
            (void)usr::sys1(usr::Nr_close, static_cast<u64>(p[0]));
            static const char z[] = "z";
            const i64 rc = usr::sys3(usr::Nr_write, static_cast<u64>(p[1]),
                                     reinterpret_cast<u64>(z), 1);
            usr::write_str("t22: 忽略 SIGPIPE 后 write=");
            usr::write_num(static_cast<u64>(rc));
            usr::write_str("\n");
            usr::write_str(rc == -32 ? "t22: T22-OK-EPIPE\n" : "t22: MISS epipe\n");
            (void)usr::sys1(usr::Nr_exit, 0);
        }
        u64 st = 0;
        (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid),
                        reinterpret_cast<u64>(&st), 0, 0);
    }

    // ---- ⑤ Max_channels：槽位用完必须回明确错误，而不是静默 ----
// 做法：反复 `pipe2` 并把写端关掉（只留读端），直到失败。失败必须是 `-ENFILE`(23)
// （系统级通道表满），不能是 0、也不能和不相关的失败混成同一个码。
// 最后把留下的读端全部关掉，再建一条 —— 必须又能用，说明那是资源上限而不是"坏了"；
// 这一步同时验证"进程退出/关闭时通道真的被回收"。
// 两条标记分开：`T22-OK-CHAN-FULL` 与 `T22-OK-CHAN-RECLAIM`。
    {
        static u64 held[20] = { 9 };          // 非零初值：用户程序不能有 .bss
        unsigned n = 0;
        i64 err = 0;
        for (unsigned k = 0; k < 20; ++k) {
            u32 p[2] = { 0, 0 };
            const i64 rc = usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(p), 0);
            if (rc != 0) { err = rc; break; }
            (void)usr::sys1(usr::Nr_close, static_cast<u64>(p[1]));
            if (n < 20) { held[n++] = p[0]; }
        }
        usr::write_str("t22: 通道耗尽前建成的管道数=");
        usr::write_num(n);
        usr::write_str(" 失败 errno=");
        usr::write_num(static_cast<u64>(err));
        usr::write_str("\n");
        usr::write_str((err == -23 && n >= 4) ? "t22: T22-OK-CHAN-FULL\n"
                                             : "t22: MISS chan-full\n");
        for (unsigned k = 0; k < n; ++k) {
            (void)usr::sys1(usr::Nr_close, held[k]);
        }
        u32 q[2] = { 0, 0 };
        const i64 again = usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(q), 0);
        usr::write_str((again == 0) ? "t22: T22-OK-CHAN-RECLAIM\n"
                                    : "t22: MISS chan-reclaim\n");
        if (again == 0) {
            (void)usr::sys1(usr::Nr_close, static_cast<u64>(q[0]));
            (void)usr::sys1(usr::Nr_close, static_cast<u64>(q[1]));
        }
    }

    // ---- ⑥ mkdirat / chdir / getcwd（可写目录面的三条）----
    {
        const i64 m1 = usr::sys3(usr::Nr_mkdirat, static_cast<u64>(-100),
                                 reinterpret_cast<u64>("/d1"), 0o755);
        const i64 m2 = usr::sys3(usr::Nr_mkdirat, static_cast<u64>(-100),
                                 reinterpret_cast<u64>("/d1"), 0o755);
        const i64 m3 = usr::sys3(usr::Nr_mkdirat, static_cast<u64>(-100),
                                 reinterpret_cast<u64>("/nodir/x"), 0o755);
        usr::write_str("t22: mkdirat rc=");
        usr::write_num(static_cast<u64>(m1));
        usr::write_str(" 重复=");
        usr::write_num(static_cast<u64>(m2));
        usr::write_str(" 父不存在=");
        usr::write_num(static_cast<u64>(m3));
        usr::write_str("\n");
        usr::write_str((m1 == 0 && m2 == -17 && m3 == -2) ? "t22: T22-OK-MKDIRAT\n"
                                                         : "t22: MISS mkdirat\n");

        // `chdir` 到归档里的目录 `/bin`，然后相对路径必须相对它解析：`/bin/echo` 存在而 `/echo`
// 不存在 —— 这一对才把"cwd 真的生效"判开（只判 chdir 回 0 是假成功）。
        const i64 c1 = usr::sys1(usr::Nr_chdir, reinterpret_cast<u64>("/bin"));
        char cw[64] = { ' ' };
        const i64 g1 = usr::sys2(usr::Nr_getcwd, reinterpret_cast<u64>(cw), sizeof(cw));
        const i64 rel_ok = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                                     reinterpret_cast<u64>("echo"), 0, 0);
        if (rel_ok >= 3) { (void)usr::sys1(usr::Nr_close, static_cast<u64>(rel_ok)); }
        const i64 c2 = usr::sys1(usr::Nr_chdir, reinterpret_cast<u64>("/"));
        const i64 rel_bad = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                                      reinterpret_cast<u64>("echo"), 0, 0);
        const i64 c3 = usr::sys1(usr::Nr_chdir, reinterpret_cast<u64>("/hello.txt"));
        const i64 c4 = usr::sys1(usr::Nr_chdir, reinterpret_cast<u64>("/nosuchdir"));
        usr::write_str("t22: chdir(/bin)=");
        usr::write_num(static_cast<u64>(c1));
        usr::write_str(" cwd=\"");
        usr::write_str(cw);
        usr::write_str("\" 相对打开 echo=");
        usr::write_num(static_cast<u64>(rel_ok));
        usr::write_str(" 回根后再打开=");
        usr::write_num(static_cast<u64>(rel_bad));
        usr::write_str(" chdir(文件)=");
        usr::write_num(static_cast<u64>(c3));
        usr::write_str(" chdir(不存在)=");
        usr::write_num(static_cast<u64>(c4));
        usr::write_str("\n");
        const bool cw_ok = (cw[0] == '/' && cw[1] == 'b' && cw[2] == 'i' && cw[3] == 'n'
                            && cw[4] == 0);
        usr::write_str((c1 == 0 && c2 == 0 && g1 > 0 && cw_ok && rel_ok >= 3 && rel_bad == -2
                        && c3 == -20 && c4 == -2) ? "t22: T22-OK-CHDIR\n"
                                                  : "t22: MISS chdir\n");
    }

    // ---- ⑦ renameat2：成功路径 + 三条失败路径（源不存在 / 目标归档 / flags != 0；@see docs/abi/riscv64-syscalls.tsv）----
    {
        constexpr u64 kO_CREAT = 0x40, kO_WRONLY = 1;
        const i64 f1 = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                                 reinterpret_cast<u64>("/f9"),
                                 kO_CREAT | kO_WRONLY, 0o644);
        if (f1 >= 3) { (void)usr::sys1(usr::Nr_close, static_cast<u64>(f1)); }
        const i64 r1 = usr::sys6(usr::Nr_renameat2, static_cast<u64>(-100),
                                 reinterpret_cast<u64>("/f9"), static_cast<u64>(-100),
                                 reinterpret_cast<u64>("/f10"), 0, 0);
        const i64 r2 = usr::sys6(usr::Nr_renameat2, static_cast<u64>(-100),
                                 reinterpret_cast<u64>("/f10"), static_cast<u64>(-100),
                                 reinterpret_cast<u64>("/hello.txt"), 0, 0);
        const i64 r3 = usr::sys6(usr::Nr_renameat2, static_cast<u64>(-100),
                                 reinterpret_cast<u64>("/nosuch"), static_cast<u64>(-100),
                                 reinterpret_cast<u64>("/f11"), 0, 0);
        const i64 r4 = usr::sys6(usr::Nr_renameat2, static_cast<u64>(-100),
                                 reinterpret_cast<u64>("/f10"), static_cast<u64>(-100),
                                 reinterpret_cast<u64>("/f10"), 1 /*RENAME_NOREPLACE*/, 0);
        const i64 op = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                                 reinterpret_cast<u64>("/f10"), 0, 0);
        if (op >= 3) { (void)usr::sys1(usr::Nr_close, static_cast<u64>(op)); }
        const i64 gone = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                                   reinterpret_cast<u64>("/f9"), 0, 0);
        usr::write_str("t22: renameat2 rc=");
        usr::write_num(static_cast<u64>(r1));
        usr::write_str(" 目标归档=");
        usr::write_num(static_cast<u64>(r2));
        usr::write_str(" 源不存在=");
        usr::write_num(static_cast<u64>(r3));
        usr::write_str(" flags!=0=");
        usr::write_num(static_cast<u64>(r4));
        usr::write_str(" 新名可开=");
        usr::write_num(static_cast<u64>(op));
        usr::write_str(" 旧名=");
        usr::write_num(static_cast<u64>(gone));
        usr::write_str("\n");
        usr::write_str((r1 == 0 && r2 == -30 && r3 == -2 && r4 == -22 && op >= 3
                        && gone == -2) ? "t22: T22-OK-RENAMEAT2\n"
                                       : "t22: MISS renameat2\n");
    }

    // ---- ⑧ unlinkat：成功路径 + 三条失败路径（删归档 / 重复删 / AT_REMOVEDIR 用在文件上）----
    {
        const i64 u1 = usr::sys3(usr::Nr_unlinkat, static_cast<u64>(-100),
                                 reinterpret_cast<u64>("/f10"), 0);
        const i64 gone = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                                   reinterpret_cast<u64>("/f10"), 0, 0);
        const i64 u2 = usr::sys3(usr::Nr_unlinkat, static_cast<u64>(-100),
                                 reinterpret_cast<u64>("/f10"), 0);
        const i64 u3 = usr::sys3(usr::Nr_unlinkat, static_cast<u64>(-100),
                                 reinterpret_cast<u64>("/hello.txt"), 0);
        const i64 u4 = usr::sys3(usr::Nr_unlinkat, static_cast<u64>(-100),
                                 reinterpret_cast<u64>("/f10"), 0x200 /*AT_REMOVEDIR*/);
        usr::write_str("t22: unlinkat rc=");
        usr::write_num(static_cast<u64>(u1));
        usr::write_str(" 之后打开=");
        usr::write_num(static_cast<u64>(gone));
        usr::write_str(" 再删=");
        usr::write_num(static_cast<u64>(u2));
        usr::write_str(" 归档=");
        usr::write_num(static_cast<u64>(u3));
        usr::write_str(" AT_REMOVEDIR=");
        usr::write_num(static_cast<u64>(u4));
        usr::write_str("\n");
        /* u4：`/f10` 此时已经不存在，而 `AT_REMOVEDIR` 现在走 rmdir 语义，
         * 所以不存在回 `-ENOENT(-2)`，不再是一律 `-EINVAL(-22)`
         * （参见 docs/v1/verify/V14.md 第五节第 2 条的修订）。 */
        usr::write_str((u1 == 0 && gone == -2 && u2 == -2 && u3 == -30 && u4 == -2)
                       ? "t22: T22-OK-UNLINKAT\n" : "t22: MISS unlinkat\n");
    }

    // ---- ⑨ mprotect：权限真的改了（子进程写只读页必须被 SIGSEGV 打死）----
// 只判"返回 0"是假成功：`mprotect` 返回 0 而页权限没变，在日志上与成功一模一样。
// 这条判据让一个子进程在 `mprotect(PROT_READ)` 之后去写那一页 —— 它必须被 SIGSEGV(11) 终止；
// 同时把三条失败路径钉住：未映射回 -ENOMEM、未对齐回 -EINVAL、只写（无读）回 -EINVAL。
// 只读页仍然要读得到（`keep == 0x5A`）：权限是"只读"，不是"没有"。
    {
        const i64 mp = usr::sys6(usr::Nr_mmap, 0, 4096,
                                 usr::Prot_read | usr::Prot_write,
                                 usr::Map_private | usr::Map_anonymous, 0, 0);
        i64 e_unmapped = 0, e_align = 0, e_wonly = 0, e_ok = 0, keep = 0;
        if (mp > 0) {
            auto* const page = reinterpret_cast<volatile unsigned char*>(mp);
            page[0] = 0x5A;
            e_ok = usr::sys3(usr::Nr_mprotect, static_cast<u64>(mp), 4096, usr::Prot_read);
            keep = page[0];                          // 只读仍然读得到
            e_unmapped = usr::sys3(usr::Nr_mprotect, 0x9000'0000ull, 4096, usr::Prot_read);
            e_align = usr::sys3(usr::Nr_mprotect, static_cast<u64>(mp) + 1, 4096,
                                usr::Prot_read);
            e_wonly = usr::sys3(usr::Nr_mprotect, static_cast<u64>(mp), 4096,
                                usr::Prot_write);
        }
        usr::write_str("t22: mprotect 成功=");
        usr::write_num(static_cast<u64>(e_ok));
        usr::write_str(" 未映射=");
        usr::write_num(static_cast<u64>(e_unmapped));
        usr::write_str(" 未对齐=");
        usr::write_num(static_cast<u64>(e_align));
        usr::write_str(" 只写=");
        usr::write_num(static_cast<u64>(e_wonly));
        usr::write_str(" 只读后读到=");
        usr::write_num(static_cast<u64>(keep));
        usr::write_str("\n");

        // 关键的判别：同一个页改成只读之后再去写，必须死 —— 这才是"权限真的改了"。
        const i64 kid = usr::sys0(usr::Nr_clone);
        if (kid == 0) {
            const i64 c = usr::sys6(usr::Nr_mmap, 0, 4096,
                                    usr::Prot_read | usr::Prot_write,
                                    usr::Map_private | usr::Map_anonymous, 0, 0);
            if (c <= 0) { (void)usr::sys1(usr::Nr_exit_group, 31); }
            auto* const cp = reinterpret_cast<volatile unsigned char*>(c);
            cp[0] = 1;
            (void)usr::sys3(usr::Nr_mprotect, static_cast<u64>(c), 4096, usr::Prot_read);
            cp[0] = 2;                               // 必须在这里被 SIGSEGV 打死
            usr::write_str("t22: BAD 只读页竟然写成功（mprotect 假成功）\n");
            (void)usr::sys1(usr::Nr_exit_group, 32);
        }
        u64 st = 0;
        (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid),
                        reinterpret_cast<u64>(&st), 0, 0);
        usr::write_str("t22: 写只读页的 wait 状态=");
        usr::write_num(st);
        usr::write_str("\n");
        const bool ok = (e_ok == 0 && e_unmapped == -12 && e_align == -22 && e_wonly == -22
                         && keep == 0x5A && st == 11);
        usr::write_str(ok ? "t22: T22-OK-MPROTECT\n" : "t22: MISS mprotect\n");
        if (mp > 0) { (void)usr::sys2(usr::Nr_munmap, static_cast<u64>(mp), 4096); }
    }

    // ---- ⑩ 这一版范围内的 shell 特性：`for` / `while` / `if` / 内建 ----
// 由真实的 busybox sh 执行，标记由脚本自己打，`make test` 逐条 grep。
// 四条脚本分开跑：语法面（for/while/if）、管道 + read、cd + $(pwd)、trap + kill。
    {
        static const char script_a[] =
            "for i in a b c; do echo T22-OK-FOR-$i; done; "
            "i=0; while [ $i -lt 3 ]; do echo T22-OK-WHILE-$i; i=$((i+1)); done; "
            "if false; then echo T22-BAD-IF; elif true; then echo T22-OK-IF-THEN; "
            "else echo T22-BAD-ELSE; fi";
        static const char script_b[] =
            "echo pipe-x | while read l; do echo T22-OK-READ-$l; done";
        static const char script_c[] =
            "cd /bin && echo T22-OK-CD-$(pwd)";
        // `trap` 是真实 musl 布局的信号判据：ash 的 trap 内建走 `sigaction()` 装处理器，
// 处理器返回必须经由内核的蹦床页。它同时覆盖 `SA_RESTART` 等 flags 被读对
// （旧实现读到的 flags 是掩码里的一字节，全是垃圾）。
        static const char script_d[] =
            "trap 'echo T22-OK-SH-TRAP' USR1; kill -USR1 $$; echo T22-OK-SH-TRAP-AFTER";
        static const char* const scripts[4] = { script_a, script_b, script_c, script_d };
        for (unsigned s = 0; s < 4; ++s) {
            const i64 kid = usr::sys0(usr::Nr_clone);
            if (kid == 0) {
                static char q0[] = "busybox";
                static char q1[] = "sh";
                static char q2[] = "-c";
                static char buf[256] = { ' ' };
                unsigned w = 0;
                while (scripts[s][w] != 0 && w < sizeof(buf) - 1) { buf[w] = scripts[s][w]; ++w; }
                buf[w] = 0;
                static char* qav[5] = { q0, q1, q2, buf, nullptr };
                qav[3] = buf;                        // 每次都用刚填好的那份脚本
                (void)usr::sys4(usr::Nr_execve, reinterpret_cast<u64>("/bin/busybox"),
                                reinterpret_cast<u64>(qav), 0, 0);
                usr::write_str("t22: MISS exec shell-features\n");
                (void)usr::sys1(usr::Nr_exit_group, 41);
            }
            u64 st = 0;
            (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid),
                            reinterpret_cast<u64>(&st), 0, 0);
        }
        //  `cd` 会把 shell 自己的 cwd 改掉，但它跑在子进程里  不影响我们。
        // 这里把本进程的 cwd 复位，免得后续（若有）判据踩到。
        (void)usr::sys1(usr::Nr_chdir, reinterpret_cast<u64>("/"));
    }
    /* `ls -l` 的权限段与日期列一直只由独立探针证明，不在门禁里（这个缺口记在
     * V14 验收记录的覆盖边界一节（参见 docs/v1/verify/V14.md））。这里把它拉进门禁：跑一次
     * `busybox ls -l /hello.txt`，子进程以 0 退出就打 T22-OK-LSL；
     * 权限段与日期列的断言由 Makefile 在 run.log 上 grep 同一条输出行。
     * 归档条目的 mtime 是打包时的固定值（1600000000 对应 2020-09-13），所以日期可断言。 */
    {
        const i64 kid = usr::sys0(usr::Nr_clone);
        if (kid == 0) {
            static char q0[] = "busybox";
            static char q1[] = "ls";
            static char q2[] = "-l";
            static char q3[] = "/hello.txt";
            static char* qav[5] = { q0, q1, q2, q3, nullptr };
            (void)usr::sys4(usr::Nr_execve, reinterpret_cast<u64>("/bin/busybox"),
                            reinterpret_cast<u64>(qav), 0, 0);
            usr::write_str("t22: MISS exec ls-l\n");
            (void)usr::sys1(usr::Nr_exit_group, 42);
        }
        u64 st = 0;
        (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid), reinterpret_cast<u64>(&st), 0, 0);
        usr::write_str(st == 0 ? "t22: T22-OK-LSL\n" : "t22: MISS ls -l 退出码非 0\n");
    }
    /* 未实现 applet 的运行时证据。此前这一类只有源码级证据（编号没定义就回 -ENOSYS），
     * 没有运行日志。以 ln 为例：它走 linkat，本内核没有这个编号，所以必须失败，
     * 而且不能在覆盖层里造出目标文件。同类的 truncate/mount/chown/chmod/fg/bg/jobs
     * 的分类与理由记在 V14 验收记录的覆盖边界一节（参见 docs/v1/verify/V14.md）。 */
    {
        (void)usr::sys1(usr::Nr_unlinkat, reinterpret_cast<u64>("/lnprobe"));
        const i64 kid = usr::sys0(usr::Nr_clone);
        if (kid == 0) {
            static char q0[] = "busybox";
            static char q1[] = "ln";
            static char q2[] = "/hello.txt";
            static char q3[] = "/lnprobe";
            static char* qav[5] = { q0, q1, q2, q3, nullptr };
            (void)usr::sys4(usr::Nr_execve, reinterpret_cast<u64>("/bin/busybox"),
                            reinterpret_cast<u64>(qav), 0, 0);
            usr::write_str("t22: MISS exec ln\n");
            (void)usr::sys1(usr::Nr_exit_group, 43);
        }
        u64 st = 0;
        (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid), reinterpret_cast<u64>(&st), 0, 0);
        u64 probe[32] = {};
        const i64 fs = usr::sys4(usr::Nr_newfstatat, static_cast<u64>(-100),
                                 reinterpret_cast<u64>("/lnprobe"),
                                 reinterpret_cast<u64>(probe), 0);
        const bool ok = (st != 0) && (fs == -2);          // 失败退出，且目标是 ENOENT
        usr::write_str(ok ? "t22: T22-OK-NO-LINKAT\n" : "t22: MISS ln 行为\n");
    }
    /* 深嵌套命令替换：`$( )` 每层都要再 fork 一个子 shell，输出经管道回流。
     * 本项此前只有"长脚本"那条边界，没有嵌套深度这条，现在补上（这个缺口记在
     * V14 验收记录的覆盖边界一节，参见 docs/v1/verify/V14.md）。
     * 判据分两半：子进程以 0 退出，且日志里出现三层内的令牌。 */
    {
        const i64 kid = usr::sys0(usr::Nr_clone);
        if (kid == 0) {
            static char q0[] = "busybox";
            static char q1[] = "sh";
            static char q2[] = "-c";
            static char q3[] = "echo $(echo $(echo $(echo T22-NESTED-DEEP-OK)))";
            static char* qav[5] = { q0, q1, q2, q3, nullptr };
            (void)usr::sys4(usr::Nr_execve, reinterpret_cast<u64>("/bin/busybox"),
                            reinterpret_cast<u64>(qav), 0, 0);
            usr::write_str("t22: MISS exec nested\n");
            (void)usr::sys1(usr::Nr_exit_group, 44);
        }
        u64 st = 0;
        (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid), reinterpret_cast<u64>(&st), 0, 0);
        usr::write_str(st == 0 ? "t22: T22-OK-NESTED-SUBST\n" : "t22: MISS nested subst\n");
    }
    /* 管道容量与满员语义（这个缺口记在验收记录的覆盖边界一节，
     * 参见 docs/v1/verify/V14.md）。Pipe_bytes = 4096，写的分块是 512。
     * 三格：一次写 8000 只能收下 4096（精确值，短写是 POSIX 允许的）；
     * 再写 1 字节时满员必须回 -EAGAIN(-11)，不许回 0；读回 4096 且内容逐字节对。 */
    {
        u32 p[2] = { 0, 0 };
        if (usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(p), 0) != 0) {
            usr::write_str("t22: MISS pipe2(cap)\n");
        } else {
            // 非零初值让它落进 .data 而不是 .bss（用户程序不许有 .bss）。
            static unsigned char big[8000] = { 1 };
            for (unsigned i = 0; i < sizeof(big); ++i) { big[i] = static_cast<unsigned char>(i & 0x7Fu); }
            const i64 w1 = usr::sys3(usr::Nr_write, static_cast<u64>(p[1]),
                                     reinterpret_cast<u64>(big), sizeof(big));
            const i64 w2 = usr::sys3(usr::Nr_write, static_cast<u64>(p[1]),
                                     reinterpret_cast<u64>(big), 1);
            // 单条 read 至多取 kChunk(512) 个字节（短读，POSIX 允许），所以分两次取满 4096，
            // 同时把"单条读的分块上限"也一起验了（第一格必须是 512）。
            static unsigned char back[4096] = { 1 };
            const i64 r1 = usr::sys3(usr::Nr_read, static_cast<u64>(p[0]),
                                     reinterpret_cast<u64>(back), sizeof(back));
            unsigned total = (r1 > 0) ? static_cast<unsigned>(r1) : 0;
            bool match = (r1 > 0);
            for (unsigned i = 0; match && i < total && i < 4096; ++i) { match = back[i] == big[i]; }
            while (match && total < 4096) {
                const i64 rn = usr::sys3(usr::Nr_read, static_cast<u64>(p[0]),
                                         reinterpret_cast<u64>(back) + total, 4096 - total);
                if (rn <= 0) { match = false; break; }
                for (int k = 0; match && k < static_cast<int>(rn); ++k) {
                    match = back[total + static_cast<unsigned>(k)] == big[total + static_cast<unsigned>(k)];
                }
                total += static_cast<unsigned>(rn);
            }
            const bool ok = (w1 == 4096) && (w2 == -11) && (r1 == 512) && match && (total == 4096);
            if (ok) {
                usr::write_str("t22: T22-OK-PIPE-CAP\n");
            } else {
                usr::write_str("t22: MISS pipe cap w1=");
                usr::write_num(static_cast<u64>(w1));
                usr::write_str(" w2=");
                usr::write_num(static_cast<u64>(w2));
                usr::write_str(" r1=");
                usr::write_num(static_cast<u64>(r1));
                usr::write_str(" total=");
                usr::write_num(static_cast<u64>(total));
                usr::write_str("\n");
            }
        }
        (void)usr::sys1(usr::Nr_close, static_cast<u64>(p[0]));
        (void)usr::sys1(usr::Nr_close, static_cast<u64>(p[1]));
    }
}

// @brief 入口：真的收 `argc`/`argv`（内核按 RISC-V ELF psABI 放在 `a0`/`a1`，栈顶也摆了同一份）。
// @post  正常路径不返回；argv 门禁的判据由 `/bin/echo` 那一侧打印。
// @brief 执行生命周期与打开描述的用户态回归，父进程保留真实 wait 状态供门禁检查。
void run_n1_tests() noexcept
{
    const i64 kid = usr::sys0(usr::Nr_clone);
    if (kid == 0) {
        static char name[] = "n1";
        static char* argv[2] = { name, nullptr };
        (void)usr::sys4(usr::Nr_execve, reinterpret_cast<u64>("/bin/n1"),
                        reinterpret_cast<u64>(argv), 0, 0);
        (void)usr::sys1(usr::Nr_exit_group, 127);
        for (;;) { }
    }
    u64 status = 0;
    const i64 waited = kid > 0 ? usr::sys4(usr::Nr_wait4, static_cast<u64>(kid),
                                          reinterpret_cast<u64>(&status), 0, 0) : -1;
    usr::write_str("n1: child status=");
    usr::write_num(waited == kid && kid > 0 ? status : 65535);
    usr::write_str("\n");
}

void run_n2_tests() noexcept
{
    const i64 kid = usr::sys0(usr::Nr_clone);
    if (kid == 0) {
        static char name[] = "n2";
        static char* argv[2] = { name, nullptr };
        (void)usr::sys4(usr::Nr_execve, reinterpret_cast<u64>("/bin/n2"),
                        reinterpret_cast<u64>(argv), 0, 0);
        (void)usr::sys1(usr::Nr_exit_group, 127);
        for (;;) { }
    }
    u64 status = 0;
    const i64 waited = kid > 0 ? usr::sys4(usr::Nr_wait4, static_cast<u64>(kid),
                                          reinterpret_cast<u64>(&status), 0, 0) : -1;
    usr::write_str("n2: child status=");
    usr::write_num(waited == kid && kid > 0 ? status : 65535);
    usr::write_str("\n");
}

extern "C" void _start(long argc, char** argv) noexcept
{
    (void)argc; (void)argv;   // init 自己不读参数（由 /bin/echo 读）
    // ---- V13：SCM_RIGHTS —— fd 跨越主体边界传递（判据的后一半；@see docs/v1/现状报告.md）----
// 关键设计：子进程从来没有打开过 `/hello.txt`，它只能用从套接字收到的那一个 fd 去读；
// 读出来了，就说明这个能力真的跨过了主体边界（能力模型 C2 的途径 ③，@see docs/v1/现状报告.md）。
// 前半段（父进程打开文件并把 fd 塞进 cmsghdr）在同一个块的后面；这里先把接收侧讲清：
// 收到之后用 `rd32(ctl + 16)` 取那个 int（cmsghdr 头 16 字节之后就是 fd 本体）。
    {
        u32 sv[2] = { 0, 0 };
        if (usr::sys4(usr::Nr_socketpair, 1 /*AF_UNIX*/, 1 /*SOCK_STREAM*/, 0,
                      reinterpret_cast<u64>(sv)) != 0) {
            usr::write_str("fdpass: socketpair FAILED\n");
            (void)usr::sys1(usr::Nr_exit, 18);
        }

        const i64 kid = usr::sys0(usr::Nr_clone);
        if (kid == 0) {
            /* ---------- 子进程 ---------- */
            (void)usr::sys1(usr::Nr_close, sv[1]);          // 只留接收端

            u8 ctl[24]{};
            char payload[16]{};
            Iovec iov{ reinterpret_cast<u64>(payload), sizeof(payload) };
            Msghdr mh{};
            mh.iov = reinterpret_cast<u64>(&iov);
            mh.iovlen = 1;
            mh.control = reinterpret_cast<u64>(ctl);
            mh.controllen = sizeof(ctl);
// 只关写端（sv[1]）而保留读端：子进程不该持有发送端，否则"fd 只能从套接字来"就不成立。
            // 子进程比父进程先跑，所以队列还是空的；v1 的 `recvmsg` 不阻塞，
// 所以"等"= 让出后重试（`sched_yield`），最多 64 次。
            i64 rc = -1;
            for (int attempt = 0; attempt < 64 && rc < 0; ++attempt) {
                rc = usr::sys3(usr::Nr_recvmsg, sv[0], reinterpret_cast<u64>(&mh), 0);
                if (rc < 0) { (void)usr::sys0(usr::Nr_sched_yield); }
            }
            if (rc < 0) {
                usr::write_str("fdpass: child recvmsg FAILED\n");
                (void)usr::sys1(usr::Nr_exit, 19);
            }
            const u32 got = rd32(ctl + 16);                 // cmsghdr 之后的那个 int
            char fbuf[64]{};
            const i64 n = usr::sys3(usr::Nr_read, got, reinterpret_cast<u64>(fbuf),
                                    sizeof(fbuf) - 1);
            if (n <= 0) {
                usr::write_str("fdpass: child read FAILED\n");
                (void)usr::sys1(usr::Nr_exit, 20);
            }
            fbuf[n] = 0;
            if (n > 0 && fbuf[n - 1] == '\n') { fbuf[n - 1] = 0; }
            usr::write_str("fdpass: child read the file it never opened: \"");
            usr::write_str(fbuf);
            usr::write_str("\"\n");
            (void)usr::sys1(usr::Nr_exit, 0);
        }

        /* ---------- 父进程 ---------- */
        (void)usr::sys1(usr::Nr_close, sv[0]);              // 只留发送端

        const i64 file_fd = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                                      reinterpret_cast<u64>("/hello.txt"), 0, 0);
        if (file_fd < 0) {
            usr::write_str("fdpass: parent openat FAILED\n");
            (void)usr::sys1(usr::Nr_exit, 21);
        }

        u8 ctl[24]{};
        u64* const p0 = reinterpret_cast<u64*>(ctl);
        u32* const p1 = reinterpret_cast<u32*>(ctl);
        p0[0] = 20;                       // cmsg_len
        p1[2] = 1;                        // SOL_SOCKET
        p1[3] = 1;                        // SCM_RIGHTS
        p1[4] = static_cast<u32>(file_fd);

        char payload[4] = { 'h', 'i', '!', 0 };
        Iovec iov{ reinterpret_cast<u64>(payload), 3 };
        Msghdr mh{};
        mh.iov = reinterpret_cast<u64>(&iov);
        mh.iovlen = 1;
        mh.control = reinterpret_cast<u64>(ctl);
        mh.controllen = sizeof(ctl);

        if (usr::sys3(usr::Nr_sendmsg, sv[1], reinterpret_cast<u64>(&mh), 0) < 0) {
            usr::write_str("fdpass: parent sendmsg FAILED\n");
            (void)usr::sys1(usr::Nr_exit, 22);
        }
        u64 st = 0;
        (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid), reinterpret_cast<u64>(&st), 0, 0);
        usr::write_str("fdpass: parent sent fd "); usr::write_num(static_cast<u64>(file_fd));
        usr::write_str(", child exit="); usr::write_num((st >> 8) & 0xFF);
        usr::write_str("\n");
    }

    signal_tests();

    // ---- P0-6：恶意用户程序（`待完成清单 §3` 的 V8 行："恶意用户程序没跑过"；@see docs/v1/待完成清单.md）----
// 内核不得靠 `sstatus.SUM` 兜底 —— 它管的是"U=1 的页能否被 S 模式访问"，
// 而 U=0 的内核页本来就允许 S 模式访问。旧实现里 `read` 完全不校验 `a1`，
// 于是一条系统调用就能让内核按用户给的地址写内核内存。
// 这里三条都要：① 内核地址回 `-EFAULT`；② 用户窗口内未映射的地址回 `-EFAULT`；
// ③ 合法地址仍然要成功（否则门禁把好路径也挡了，那是另一种自欺）。
    {
        const i64 fd = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                                 reinterpret_cast<u64>("/hello.txt"), 0, 0);
        if (fd < 0) {
            usr::write_str("hostile: open FAILED\n");
            (void)usr::sys1(usr::Nr_exit, 23);
        }
        char okbuf[8] = {};

        const i64 r1 = usr::sys3(usr::Nr_read, static_cast<u64>(fd),
                                 /* 内核的直映射 VMA（下半天窗口之外的地址） */
                                 0xFFFF'FFC0'8020'0000ull, 8);
        usr::write_str("hostile: read(kernel addr) -> ");
        usr::write_num(static_cast<u64>(r1));
        usr::write_str(r1 == -14 ? " (EFAULT) OK\n" : " BAD\n");

        const i64 r2 = usr::sys3(usr::Nr_read, static_cast<u64>(fd),
                                 /* 用户窗口内、但谁也映射过的地址 */
                                 0x0090'0000ull, 8);
        usr::write_str("hostile: read(unmapped) -> ");
        usr::write_num(static_cast<u64>(r2));
        usr::write_str(r2 == -14 ? " (EFAULT) OK\n" : " BAD\n");

        const i64 r3 = usr::sys3(usr::Nr_read, static_cast<u64>(fd),
                                 reinterpret_cast<u64>(okbuf), 4);
        usr::write_str("hostile: read(valid buf) -> ");
        usr::write_num(static_cast<u64>(r3));
        usr::write_str(r3 == 4 ? " OK\n" : " BAD\n");

        if (r1 != -14 || r2 != -14 || r3 != 4) {
            usr::write_str("hostile: 指针校验判据未通过\n");
            (void)usr::sys1(usr::Nr_exit, 24);
        }
        (void)usr::sys1(usr::Nr_close, static_cast<u64>(fd));
    }

    // ---- B2：目录列举 ----
// `ls` 已经能正确列出 initramfs（实测：`bin/`、`init`、`memtest`、`hello.txt`），
// 但暂时不放进这个流程 —— 它会让 `init` 的 `_start` 栈更深，从而触发一个尚未解决的缺陷：
// 入口的 `sp` 比 `&argc` 高 16 字节，深栈程序会把参数块的头两个 slot（`argc` / `argv[0]`）压掉。
// 见 @see docs/v1/待完成清单.md §2.5。修好之后再把它接回门禁。
// （这一段只是留档：`ls` 的输出当前不进 make test。）

    usr::write_str("init: start\n");

    // ---- V13：pipe2（判据的前一半；@see docs/v1/现状报告.md）----
    {
        u32 fds[2] = { 0, 0 };
        if (usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(fds), 0) != 0) {
            usr::write_str("pipe: pipe2 FAILED\n");
            (void)usr::sys1(usr::Nr_exit, 13);
        }
        const char msg[] = "through the pipe";
        constexpr u64 k_n = sizeof(msg) - 1;
        if (usr::sys3(usr::Nr_write, fds[1], reinterpret_cast<u64>(msg), k_n) !=
            static_cast<i64>(k_n)) {
            usr::write_str("pipe: write FAILED\n");
            (void)usr::sys1(usr::Nr_exit, 14);
        }
        // 空管道读一次必须回 0（POSIX 语义，不是错误）—— 这里先确认它不返回数据。
        char probe[4] = {};
        if (usr::sys3(usr::Nr_read, fds[0], reinterpret_cast<u64>(probe), 0) != 0) {
            usr::write_str("pipe: zero-length read FAILED\n");
            (void)usr::sys1(usr::Nr_exit, 15);
        }
        char rb[32] = {};
        const i64 got = usr::sys3(usr::Nr_read, fds[0], reinterpret_cast<u64>(rb), 31);
        if (got != static_cast<i64>(k_n)) {
            usr::write_str("pipe: read FAILED\n");
            (void)usr::sys1(usr::Nr_exit, 16);
        }
        rb[got] = 0;
        usr::write_str("pipe: read \"");
        usr::write_str(rb);
        usr::write_str("\" ("); usr::write_num(static_cast<u64>(got)); usr::write_str(" bytes)\n");

        // 这一块原来写着"读空之后再读一次仍然是 0（POSIX 语义，不是错误）"—— 那句是错的：
// 此刻同一进程的写端 `fds[1]` 还开着，POSIX 下这个 `read` 应当阻塞（既不回 0 也不回错）。
// 它之所以"通过"，只因为老实现"让出 2 万次就按 EOF 返回 0"；把上界改成 1 它照样通过，
// 所以它没有在测任何阻塞语义，反而掩盖了慢生产者丢数据这件事。
// 改成三条判据，每条一个明确期望、每条一个标记（标记只在成立时打）。
// 这三条就是下面的 EOF-CLOSED / BLOCK-WAIT / EOF-ZOMBIE。
        {
            // ① 写端已关时立刻回 0（真 EOF；不是靠上界，也不是挂住）。
            (void)usr::sys1(usr::Nr_close, fds[1]);
            u64 t0 = 0;
            asm volatile("rdtime %0" : "=r"(t0));
            const i64 r1 = usr::sys3(usr::Nr_read, fds[0], reinterpret_cast<u64>(probe), 1);
            u64 t1 = 0;
            asm volatile("rdtime %0" : "=r"(t1));
            usr::write_str("t20: EOF-CLOSED read=");
            usr::write_num(static_cast<u64>(r1));
            usr::write_str(" 耗时(tick,10MHz)=");
            usr::write_num(t1 - t0);
            usr::write_str("\n");
            // "立刻"= 远小于超时档（30 s = 3e8 tick）：给 1 秒的宽限就足以区分。
            if (r1 == 0 && (t1 - t0) < 10'000'000ull) {
                usr::write_str("t20: T20-OK-EOF-CLOSED\n");
            } else {
                usr::write_str("t20: MISS eof-closed\n");
            }
            (void)usr::sys1(usr::Nr_close, fds[0]);
        }

        // ② 写端活着、数据稍后才到时 `read` 必须一直等到数据（本次修复的要害）。
        {
            u32 p2[2] = { 0, 0 };
            if (usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(p2), 0) != 0) {
                usr::write_str("t20: MISS pipe2(block-wait)\n");
            } else {
                const i64 kid = usr::sys0(usr::Nr_clone);
                if (kid == 0) {
                    (void)usr::sys1(usr::Nr_close, p2[0]);
                    // 200 ms：让写者比读者的第一次读晚到，走"空 + 有写端"那条路径。
                    static i64 ts[2] = { 0, 200'000'000 };
                    (void)usr::sys2(usr::Nr_nanosleep, reinterpret_cast<u64>(ts), 0);
                    static const char late[] = "late";
                    (void)usr::sys3(usr::Nr_write, p2[1], reinterpret_cast<u64>(late), 4);
                    (void)usr::sys1(usr::Nr_close, p2[1]);
                    (void)usr::sys1(usr::Nr_exit, 0);
                }
                (void)usr::sys1(usr::Nr_close, p2[1]);
                char lb[8] = {};
                const i64 r2 = usr::sys3(usr::Nr_read, p2[0], reinterpret_cast<u64>(lb), 4);
                (void)usr::sys1(usr::Nr_close, p2[0]);
                u64 ws = 0;
                (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid),
                                reinterpret_cast<u64>(&ws), 0, 0);
                lb[4] = 0;
                usr::write_str("t20: BLOCK-WAIT read=");
                usr::write_num(static_cast<u64>(r2));
                usr::write_str(" data=\"");
                usr::write_str(lb);
                usr::write_str("\"\n");
                if (r2 == 4 && lb[0] == 'l' && lb[1] == 'a' && lb[2] == 't' && lb[3] == 'e') {
                    usr::write_str("t20: T20-OK-BLOCK-WAIT\n");
                } else {
                    usr::write_str("t20: MISS block-wait\n");
                }
            }
        }

        // ③ 僵尸写端不算活写端：必须回 0（不挂住）—— 进程变僵尸后它的 fd 表还没回收。
        {
            u32 p3[2] = { 0, 0 };
            if (usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(p3), 0) != 0) {
                usr::write_str("t20: MISS pipe2(zombie)\n");
            } else {
                const i64 kid = usr::sys0(usr::Nr_clone);
                if (kid == 0) {
                    (void)usr::sys1(usr::Nr_close, p3[0]);
                    // 立刻退出，但持有写端：进程变僵尸后它的 fd 表还没回收。
                    (void)usr::sys1(usr::Nr_exit, 0);
                }
                (void)usr::sys1(usr::Nr_close, p3[1]);
                const i64 r3 = usr::sys3(usr::Nr_read, p3[0], reinterpret_cast<u64>(probe), 1);
                (void)usr::sys1(usr::Nr_close, p3[0]);
                u64 ws = 0;
                (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid),
                                reinterpret_cast<u64>(&ws), 0, 0);
                usr::write_str("t20: EOF-ZOMBIE read=");
                usr::write_num(static_cast<u64>(r3));
                usr::write_str("\n");
                if (r3 == 0) {
                    usr::write_str("t20: T20-OK-EOF-ZOMBIE\n");
                } else {
                    usr::write_str("t20: MISS eof-zombie\n");
                }
            }
        }
    }

    // ---- V11：open / read / close（判据的用户侧一半；@see docs/v1/现状报告.md）----
    {
        const i64 fd = usr::sys4(usr::Nr_openat, static_cast<u64>(-100), /* AT_FDCWD */
                                 reinterpret_cast<u64>("/hello.txt"), 0, 0);
        if (fd < 0) {
            usr::write_str("file: open FAILED\n");
            (void)usr::sys1(usr::Nr_exit, 9);
        }
        char buf[64]{};
        const i64 n = usr::sys3(usr::Nr_read, static_cast<u64>(fd),
                                reinterpret_cast<u64>(buf), sizeof(buf) - 1);
        if (n <= 0) {
            usr::write_str("file: read FAILED\n");
            (void)usr::sys1(usr::Nr_exit, 10);
        }
        buf[n] = 0;
        // 去掉结尾的换行，让输出整齐（判据只看内容，不看结尾那一个 \n）。
        if (n > 0 && buf[n - 1] == '\n') { buf[n - 1] = 0; }
        usr::write_str("file: read \"");
        usr::write_str(buf);
        usr::write_str("\"\n");

        // 再读一次必须回 0（到末尾了）—— 这是 POSIX 的语义，不是错误。
        const i64 again = usr::sys3(usr::Nr_read, static_cast<u64>(fd),
                                    reinterpret_cast<u64>(buf), sizeof(buf) - 1);
        if (again != 0) {
            usr::write_str("file: EOF FAILED\n");
            (void)usr::sys1(usr::Nr_exit, 11);
        }
        if (usr::sys1(usr::Nr_close, static_cast<u64>(fd)) != 0) {
            usr::write_str("file: close FAILED\n");
            (void)usr::sys1(usr::Nr_exit, 12);
        }
    }

    const i64 pid = usr::sys0(usr::Nr_clone);
    if (pid < 0) {
        usr::write_str("init: clone FAILED\n");
        (void)usr::sys1(usr::Nr_exit, 1);
    }
// ---------- 下面是 fork + exec + wait 的主链路（V10 的判据，@see docs/v1/现状报告.md）----------
    if (pid == 0) {
        /* ---- 子进程 ---- */
        usr::write_str("child: execve\n");
        // B1：这次真的把 argv 传过去（`init` 自己不读参数，由 execve 出来的程序读）。
        // B1 留档：`argv` 的代码曾经留着但没启用 —— 实测发现入口的 `a0`/`a1` 到达用户时是反的
// （用户把 `argc` 当成了 `argv`，崩在 `stval=0x2`）。内核侧 `push_arg_block` 算出来的值
// 经打印确认完全正确，所以问题在陷入返回路径或入口约定上；修好之后这段逻辑才打开。
// 行号与结论见 @see docs/v1/待完成清单.md §2.4。
        // 用静态存储：栈上局部数组会被压坏（见 @see docs/v1/待完成清单.md §2.4）。
        char a0s[] = "echo";
        char a1s[] = "hello-from-execve";
        char* av[3] = { a0s, a1s, nullptr };

        // 探针已取下（结论见 @see docs/v1/待完成清单.md §2.4）：argv 乱码是陈旧二进制的假象。
        // t6：先 execve 到 `/bin/fp`（ADR-0020 的 U 态浮点验收；@see docs/v1/子代理-t6-修复说明.md），
// 由它验证 FP 算术 / f8+fcsr 跨 trap / fork 继承 / exec 重置，然后把这里给的 argv
// 原样转发给 `/bin/chain`；`/bin/chain` 再在同一个进程里做第 2 次 execve 到 `/bin/echo`。
// 为什么需要 chain 这一跳（不能省）：trap 栈越界写的是 trap 栈页下面那一帧，
// 而那一帧只有在"本进程自己做过一次 execve、把它交出帧池之后"才可能变成新地址空间的页表
// —— 也就是只有"连续两次 execve"才真正压到那条路径。
// 见 `proc.hpp` 的 `Trap_stack_pages` 与 `user/chain.cpp`。
// argv 是原样转发的，所以 echo 那一侧的 argv 门禁判据在这里仍然成立。
        (void)usr::sys4(usr::Nr_execve, reinterpret_cast<u64>("/bin/fp"),
                        reinterpret_cast<u64>(av), 0, 0);
        usr::write_str("child: execve FAILED\n");   // 成功的话不会到这里
        (void)usr::sys1(usr::Nr_exit, 2);
    }

    /* ---- 父进程 ---- */
    usr::write_str("parent: wait4\n");
    u64 status = 0;
    const i64 reaped = usr::sys4(usr::Nr_wait4, static_cast<u64>(pid),
                                 reinterpret_cast<u64>(&status), 0, 0);
// 父进程只认"收回来的那个 pid 与 code=7"：这是 V10 全链路的唯一证据（@see docs/v1/现状报告.md）。
    usr::write_str("parent: reaped=");
    usr::write_num(static_cast<u64>(reaped));
    usr::write_str(" code=");
    usr::write_num((status >> 8) & 0xFF);       // POSIX 的 wait 状态编码
    usr::write_str("\n");

    run_n2_tests();
    run_n1_tests();

    // ---- V14/B3-1：系统调用的独立语义验收（`/bin/b3`；@see docs/v1/子代理-v14-B3-任务单.md）----
// 它逐个编号给出可判别判据（不是"代码里写了 case"）。与 busybox 的 `ENOSYS` 报告互为交叉证据：
// busybox 说"谁被调到"，它说"语义对不对"。
    {
        const i64 kid = usr::sys0(usr::Nr_clone);
        if (kid == 0) {
            static char n0[] = "b3";
            static char* nav[2] = { n0, nullptr };
            (void)usr::sys4(usr::Nr_execve, reinterpret_cast<u64>("/bin/b3"),
                            reinterpret_cast<u64>(nav), 0, 0);
            usr::write_str("b3: execve FAILED\n");
            (void)usr::sys1(usr::Nr_exit, 4);
        }
        u64 bst = 0;
        (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid),
                        reinterpret_cast<u64>(&bst), 0, 0);
        usr::write_str("b3: child exit=");
        usr::write_num((bst >> 8) & 0xFF);
        usr::write_str("\n");
    }

    // ---- F1（t8 的 blocker）回归判据：U 态故障只杀该进程（@see docs/v1/子代理-t8-独立验证.md）----
    {
        const i64 kid = usr::sys0(usr::Nr_clone);
        if (kid == 0) {
            static char f0[] = "fault";
            static char* fav[2] = { f0, nullptr };
            (void)usr::sys4(usr::Nr_execve, reinterpret_cast<u64>("/bin/fault"),
                            reinterpret_cast<u64>(fav), 0, 0);
            usr::write_str("fault: execve FAILED\n");
            (void)usr::sys1(usr::Nr_exit, 6);
        }
        u64 fst = 0;
        (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid),
                        reinterpret_cast<u64>(&fst), 0, 0);
        usr::write_str("fault: child exit=");
        usr::write_num((fst >> 8) & 0xFF);
        usr::write_str("\n");
    }

    // ---- V14/B6：把 t2 交付的静态 busybox 真跑起来（@see docs/v1/子代理-v14-busybox-获取.md）----
// 方法是标准文档 §2.2 明写的：不要预先猜缺什么 —— 让 busybox 自己报 `ENOSYS nr=N`，
// 那个数字就是下一个要补的系统调用。
// 第一个命令用 `sh -c 'echo hi'`（B3-1 的最小判据）。
// 注意这是一次独立的 fork/exec：前面的 argv 门禁与两次 execve 链不受影响。
// 退出码与 wait 状态都打出来：status 为 0 才算"真的跑通了"。
// （busybox 是静态链接的，所以它自己发起的每一条系统调用都在考内核。）
    {
        const i64 kid = usr::sys0(usr::Nr_clone);
        if (kid < 0) {
            usr::write_str("busybox: clone FAILED rc=");
            usr::write_num(static_cast<u64>(kid));
            usr::write_str("\n");
        }
        if (kid == 0) {
            // 静态存储：用户程序不能有 `.bss`（`user.ld` 的 ASSERT 钉住），
// 而这些是常量初始化，落在 `.data`，合法。
            static char b0[] = "busybox";
            static char b1[] = "sh";
            static char b2[] = "-c";
            static char b3[] = "echo hi-from-busybox-sh";
            static char* bav[5] = { b0, b1, b2, b3, nullptr };
            (void)usr::sys4(usr::Nr_execve, reinterpret_cast<u64>("/bin/busybox"),
                            reinterpret_cast<u64>(bav), 0, 0);
            usr::write_str("busybox: execve FAILED\n");
            (void)usr::sys1(usr::Nr_exit, 3);
        }
        u64 bst = 0;
        (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid),
                        reinterpret_cast<u64>(&bst), 0, 0);
        usr::write_str("busybox: child exit=");
        usr::write_num((bst >> 8) & 0xFF);
        usr::write_str(" status=");
        usr::write_num(bst);
        usr::write_str("\n");
    }

    // ---- V14/B6：一个基础 applet（不是 sh 的内建；@see docs/v1/子代理-v14-实现说明.md）----
// `busybox uname -m` 会把 argv 分派到 `uname` applet，从而走我们新实现的 `uname(160)`（合成视图），
// 输出 `riscv64`。
// 与上一条的区别：上一条只到 `sh` 的内建 `echo`，这一条真的换了 applet。
    {
        usr::write_str("busybox: 现在跑 applet `uname -m` ->\n");
        const i64 kid = usr::sys0(usr::Nr_clone);
        if (kid == 0) {
            static char c0[] = "busybox";
            static char c1[] = "uname";
            static char c2[] = "-m";
            static char* cav[4] = { c0, c1, c2, nullptr };
            (void)usr::sys4(usr::Nr_execve, reinterpret_cast<u64>("/bin/busybox"),
                            reinterpret_cast<u64>(cav), 0, 0);
            usr::write_str("busybox: applet execve FAILED\n");
            (void)usr::sys1(usr::Nr_exit, 5);
        }
        u64 ast = 0;
        (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid),
                        reinterpret_cast<u64>(&ast), 0, 0);
        usr::write_str("busybox: applet uname child exit=");
        usr::write_num((ast >> 8) & 0xFF);
        usr::write_str("\n");
    }

    // ---- 可写文件系统的四条重定向判据，动作经真实 busybox 的 sh 执行 ----
// 分工：shell 只负责做动作（`>`、`>>`、`touch`），内容由 init 自己读回来逐字节比对。
// 这样分工是因为本内核的管道是非阻塞的，shell 的命令替换会在子进程写入之前读到 0，
// 判定放在 shell 里就不可靠（那是管道阻塞语义缺失的症状，留给第三波）；
// 而"写"这件事仍然必须由 busybox 的 sh 真实发起，这是判据的要害。
// 每条脚本都短于 128 字节（单条 argv 字符串的上限）。
// 四条判据是"新建 / 追加 / 截断 / touch 不破坏内容"。
    {
        static const char* ops[4] = {
            "echo hi-1 > /f1",
            "echo m >> /f1",
            "echo zz > /f1",
            "busybox touch /f1",
        };
        static const char* want[4] = { "hi-1\n", "hi-1\nm\n", "zz\n", "zz\n" };
        static const char* mark[4] = { "T16-OK-NEW", "T16-OK-APP", "T16-OK-TRUNC", "T16-OK-TOUCH" };
        for (unsigned i = 0; i < 4; ++i) {
            const i64 kid = usr::sys0(usr::Nr_clone);
            if (kid == 0) {
                static char e0[] = "busybox";
                static char e1[] = "sh";
                static char e2[] = "-c";
                static char es[96] = { ' ' };
                unsigned k = 0;
                while (ops[i][k] != 0 && k < sizeof(es) - 1) { es[k] = ops[i][k]; ++k; }
                es[k] = 0;
                static char* eav[5] = { e0, e1, e2, es, nullptr };
                (void)usr::sys4(usr::Nr_execve, reinterpret_cast<u64>("/bin/busybox"),
                                reinterpret_cast<u64>(eav), 0, 0);
                (void)usr::sys1(usr::Nr_exit_group, 5);
            }
            u64 st = 0;
            (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid),
                            reinterpret_cast<u64>(&st), 0, 0);

            static char got[64] = { ' ' };
            got[0] = 0;
            const i64 fd = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                                     reinterpret_cast<u64>("/f1"), 0, 0);
            i64 n = -1;
            if (fd >= 3) {
                n = usr::sys3(usr::Nr_read, static_cast<u64>(fd),
                              reinterpret_cast<u64>(got), sizeof(got) - 1);
                (void)usr::sys1(usr::Nr_close, static_cast<u64>(fd));
                if (n >= 0) { got[n] = 0; }
            }
            bool ok = (n >= 0) && ((st >> 8) & 0xFF) == 0;
            if (ok) {
                for (unsigned k = 0;; ++k) {
                    if (got[k] != want[i][k]) { ok = false; break; }
                    if (want[i][k] == 0) { break; }
                }
            }
            // 成功才打带 T16-OK 的标记；失败打另一种字符串 ——
// 失败信息里绝不能出现标记本身，否则门禁的 grep 会被自己的失败信息喂饱，
// 那条门禁就永远红不了（等于没判）。
            if (ok) {
                usr::write_str("t16: ");
                usr::write_str(mark[i]);
                usr::write_str("\n");
            } else {
                usr::write_str("t16: MISS step ");
                usr::write_num(i);
                usr::write_str("\n");
            }
        }
    }

    // 再直接问一次 `utimensat`：`busybox touch` 在这一步失败时也可能以 0 退出，
// 所以"系统调用真的存在且回 0"必须自己单独判，不能靠 shell 的退出码 ——
// 否则这条门禁永远红不了，等于没有判。
    {
        const i64 ut = usr::sys4(usr::Nr_utimensat, static_cast<u64>(-100),
                                 reinterpret_cast<u64>("/f1"), 0, 0);
        usr::write_str(ut == 0 ? "t16: T16-OK-UTIM-OVERLAY\n" : "t16: MISS utimensat\n");
    }
    /* 归档条目是只读存储：改它的时间戳必须回 -EROFS，不能"接受但不记"。
     * 这里同时给出正对照（覆盖层条目回 0，由上面的 T16-OK-UTIM 承担），
     * 免得"一律回 -EROFS"的实现也能过。 */
    {
        const i64 bad = usr::sys4(usr::Nr_utimensat, static_cast<u64>(-100),
                                  reinterpret_cast<u64>("/hello.txt"), 0, 0);
        usr::write_str(bad == -30 ? "t16: T16-OK-UTIM-ARCHIVE\n" : "t16: MISS utimensat archive\n");
    }

    // ---- 时间戳必须"写得进、读得回"（否则 utimensat 就是假成功）----
// 写一个已知的 mtime，再用两条独立路径读回来比对：`fstat` 与 `newfstatat`。
// 两条都等于那个已知值才算过 —— 只到"系统调用返回 0"不算，那正是上一版的错。
// （`mtime` 在 `struct stat` 里偏移 88：两条路径读的是同一个字段。）
    {
        static u8 ts[32] = { ' ' };
        const u64 known = 1700000000ull;
        // 两项 `timespec`（每项 tv_sec + tv_nsec，各 8 字节小端）：atime 与 mtime 都写同一个值。
// 逐字节算出来，别手写十进制"看起来像"的字节 —— 第一版就是那么错的。
        for (unsigned k = 0; k < 32; ++k) { ts[k] = 0; }
        for (unsigned rep = 0; rep < 2; ++rep) {
            u64 v = known;
            for (unsigned k = 0; k < 8; ++k) {
                ts[rep * 16 + k] = static_cast<u8>(v & 0xFFull);
                v >>= 8;
            }
            for (unsigned k = 8; k < 16; ++k) { ts[rep * 16 + k] = 0; }
        }
        const i64 set = usr::sys4(usr::Nr_utimensat, static_cast<u64>(-100),
                                  reinterpret_cast<u64>("/f1"), reinterpret_cast<u64>(ts), 0);
        // 小端读 u64：init 里没有探针那套 `rd64`，就地写一个（只有这一段用得到）。
        const auto rd = [](const u8* q) -> u64 {
            u64 v = 0;
            for (int k = 7; k >= 0; --k) { v = (v << 8) | q[k]; }
            return v;
        };
        static u8 st1[128] = { 1 };
        static u8 st2[128] = { 1 };
        const i64 fd1 = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                                  reinterpret_cast<u64>("/f1"), 0, 0);
        i64 m1 = -1, m2 = -1;
        if (fd1 >= 3) {
            (void)usr::sys2(usr::Nr_fstat, static_cast<u64>(fd1), reinterpret_cast<u64>(st1));
            (void)usr::sys1(usr::Nr_close, static_cast<u64>(fd1));
            m1 = static_cast<i64>(rd(st1 + 88));
        }
        (void)usr::sys4(usr::Nr_newfstatat, static_cast<u64>(-100),
                        reinterpret_cast<u64>("/f1"), reinterpret_cast<u64>(st2), 0);
        m2 = static_cast<i64>(rd(st2 + 88));
        const bool ok = (set == 0) && (m1 == static_cast<i64>(known))
                        && (m2 == static_cast<i64>(known));
        usr::write_str(ok ? "t18: T18-OK-MTIME\n" : "t18: MISS mtime\n");
        usr::write_str("t18: mtime fstat=");
        usr::write_num(m1);
        usr::write_str(" newfstatat=");
        usr::write_num(m2);
        usr::write_str("\n");
    }

    // ---- 长脚本：单条 argv 不能再被截断（`sh` 要能跑真实脚本）----
// 脚本长于 155 字节，末尾才打标记：截断的话标记不会出现（这就是判据）。
// 中间用 `: ;` 填充，既能拖长脚本又不会产生副作用。
    {
        static char lscript[320] = { ' ' };
        static const char head[] = "echo v18 > /f7; busybox cat /f7; ";
        static const char tail[] = "echo T18-OK-LONGARG";
        unsigned w = 0;
        for (unsigned k = 0; head[k] != 0 && w < sizeof(lscript) - 1; ++k) { lscript[w++] = head[k]; }
        for (unsigned r = 0; r < 26 && w < sizeof(lscript) - 1; ++r) {
            lscript[w++] = ':'; lscript[w++] = ' '; lscript[w++] = ';'; lscript[w++] = ' ';
        }
        for (unsigned k = 0; tail[k] != 0 && w < sizeof(lscript) - 1; ++k) { lscript[w++] = tail[k]; }
        lscript[w] = 0;
        usr::write_str("t18: 脚本长度 = ");
        usr::write_num(w);
        usr::write_str("\n");
        const i64 kid = usr::sys0(usr::Nr_clone);
        if (kid == 0) {
            static char g0[] = "busybox";
            static char g1[] = "sh";
            static char g2[] = "-c";
            static char* gav[5] = { g0, g1, g2, lscript, nullptr };
            (void)usr::sys4(usr::Nr_execve, reinterpret_cast<u64>("/bin/busybox"),
                            reinterpret_cast<u64>(gav), 0, 0);
            usr::write_str("t18: MISS exec\n");
            (void)usr::sys1(usr::Nr_exit_group, 5);
        }
        u64 st = 0;
        (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid),
                        reinterpret_cast<u64>(&st), 0, 0);
    }

    // ---- 命令替换：`$( )` 必须真的拿到子进程的输出 ----
// 这要求通道读有阻塞语义（空且仍有写端时让出重试，写端关完才是 EOF）。
// 标记 `T18-OK-CMDSUB-abc` 里的 abc 就是子进程的输出，"拿到没拿到"一眼可判。
    {
        static char cscript[96] = { ' ' };
        static const char cs[] = "X=$(busybox echo abc); echo T18-OK-CMDSUB-$X";
        unsigned w = 0;
        for (unsigned k = 0; cs[k] != 0 && w < sizeof(cscript) - 1; ++k) { cscript[w++] = cs[k]; }
        cscript[w] = 0;
        const i64 kid = usr::sys0(usr::Nr_clone);
        if (kid == 0) {
            static char h0[] = "busybox";
            static char h1[] = "sh";
            static char h2[] = "-c";
            static char* hav[5] = { h0, h1, h2, cscript, nullptr };
            (void)usr::sys4(usr::Nr_execve, reinterpret_cast<u64>("/bin/busybox"),
                            reinterpret_cast<u64>(hav), 0, 0);
            usr::write_str("t18: MISS exec cmdsub\n");
            (void)usr::sys1(usr::Nr_exit_group, 5);
        }
        u64 st = 0;
        (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid),
                        reinterpret_cast<u64>(&st), 0, 0);
    }

    // ---- 慢生产者的命令替换 ----
// 上面那条命令替换判据用的是 `busybox echo abc`：它在 subshell 的第一次 `read` 之前就把数据
// 写好了，所以从不走"空 + 有写端就该等"那条路径。把通道读退回非阻塞（也就是那个缺陷本身）
// 之后，那条门禁照样全绿 —— 它测不到阻塞语义。
// 这里用 `sleep 1` 把写者推到读者的第一次读之后，才真正测到。
// 标记是 `T20-CMDSUB-SLOW-is-abc`：`$X` 必须非空。
    {
        static char sscript[192] = { ' ' };
        static const char ss[] =
            "X=$(/bin/busybox sleep 1; echo abc); echo \"S4=[$X]\"; echo T20-CMDSUB-SLOW-is-$X";
        unsigned w = 0;
        for (unsigned k = 0; ss[k] != 0 && w < sizeof(sscript) - 1; ++k) { sscript[w++] = ss[k]; }
        sscript[w] = 0;
        const i64 kid = usr::sys0(usr::Nr_clone);
        if (kid == 0) {
            static char q0[] = "busybox";
            static char q1[] = "sh";
            static char q2[] = "-c";
            static char* qav[5] = { q0, q1, q2, sscript, nullptr };
            (void)usr::sys4(usr::Nr_execve, reinterpret_cast<u64>("/bin/busybox"),
                            reinterpret_cast<u64>(qav), 0, 0);
            usr::write_str("t20: MISS exec cmdsub-slow\n");
            (void)usr::sys1(usr::Nr_exit_group, 5);
        }
        u64 st = 0;
        (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid),
                        reinterpret_cast<u64>(&st), 0, 0);
    }

    // ---- 超长 argv 不得静默截断 ----
// 修前 1079 字节的脚本（超过 `Arg_max_len` = 1024）：第一段照跑、末尾命令无声消失。
// 修后 `execve` 回 `-E2BIG`(-7)，子进程能把这个明确结果打出来（标记只在拿到 -7 时打）。
// 脚本末尾的 `echo T20-TAIL-RAN` 是"有没有被截断"的探针 —— 它出现即失败。
    {
        static char big[1200] = { ' ' };
        static const char head[] = ": ; ";
        static const char tail[] = "echo T20-TAIL-RAN";
        unsigned w = 0;
        for (unsigned r = 0; r < 280 && w < sizeof(big) - 64; ++r) {
            for (unsigned k = 0; head[k] != 0; ++k) { big[w++] = head[k]; }
        }
        for (unsigned k = 0; tail[k] != 0 && w < sizeof(big) - 1; ++k) { big[w++] = tail[k]; }
        big[w] = 0;
        usr::write_str("t20: 超长脚本长度 = ");
        usr::write_num(w);
        usr::write_str("\n");
        const i64 kid = usr::sys0(usr::Nr_clone);
        if (kid == 0) {
            static char z0[] = "busybox";
            static char z1[] = "sh";
            static char z2[] = "-c";
            static char* zav[5] = { z0, z1, z2, big, nullptr };
            const i64 rc = usr::sys4(usr::Nr_execve, reinterpret_cast<u64>("/bin/busybox"),
                                     reinterpret_cast<u64>(zav), 0, 0);
            usr::write_str("t20: 超长 argv 的 execve 返回 = ");
            usr::write_num(static_cast<u64>(rc));
            usr::write_str("\n");
            if (rc == -7) {
                usr::write_str("t20: T20-OK-E2BIG\n");
            } else {
                usr::write_str("t20: MISS e2big\n");
            }
            (void)usr::sys1(usr::Nr_exit_group, 0);
        }
        u64 st = 0;
        (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid),
                        reinterpret_cast<u64>(&st), 0, 0);
    }

    // ---- argv 条数不得静默丢 ----
// 修前条数上限是 8：`/bin/echo` 带 10 个参数只回显 7 个（内核日志是 `argc=8`）。
// 现在是 32，且超过 32 会回 `-E2BIG` 而不是无声丢掉。
// 这条判据的证据行就是 `echo` 自己打印的整行 argv（门禁 grep 它）。
// 注意这里刻意不看退出码：`echo` 的退出码按设计是 7。
    {
        const i64 kid = usr::sys0(usr::Nr_clone);
        if (kid == 0) {
            static char e0[] = "echo";
            static char e1[] = "a1";
            static char e2[] = "a2";
            static char e3[] = "a3";
            static char e4[] = "a4";
            static char e5[] = "a5";
            static char e6[] = "a6";
            static char e7[] = "a7";
            static char e8[] = "a8";
            static char e9[] = "a9";
            static char e10[] = "a10";
            static char* eav[12] = { e0, e1, e2, e3, e4, e5, e6, e7, e8, e9, e10, nullptr };
            (void)usr::sys4(usr::Nr_execve, reinterpret_cast<u64>("/bin/echo"),
                            reinterpret_cast<u64>(eav), 0, 0);
            usr::write_str("t20: MISS exec argv10\n");
            (void)usr::sys1(usr::Nr_exit_group, 5);
        }
        u64 st = 0;
        (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid),
                        reinterpret_cast<u64>(&st), 0, 0);
        usr::write_str("t20: argv10 子进程 exit=");
        usr::write_num((st >> 8) & 0xFF);
        usr::write_str("\n");
    }

    // ---- Max_args 的边界：恰好 32 条必须被接受 ----
// 修前 `read_arg_list` 走满 32 条就直接判超限，于是"32 条 + 终止 NULL"（合法的 argv 长度）
// 被误拒（上一轮把这条取舍登记了下来）。修法是多探一格指针：那一格是 NULL 就合法。
// 这条判据把两侧都钉住：32 条便跑起来（echo 回显 30 个参数），33 条回 `-E2BIG`。
// 参数全是同一个 `p1` 指针：这里要验的是条数上限，不是内容。
// 标记是 `T22-OK-ARGV32`（门禁的那条 grep 在 @see Makefile 的 test-l2 段）。
    {
        const i64 kid = usr::sys0(usr::Nr_clone);
        if (kid == 0) {
            static char a0s[] = "echo";
            static char b1[] = "b1"; static char b2[] = "b2"; static char b3[] = "b3";
            static char b4[] = "b4"; static char b5[] = "b5"; static char b6[] = "b6";
            static char b7[] = "b7"; static char b8[] = "b8"; static char b9[] = "b9";
            static char b10[] = "b10"; static char b11[] = "b11"; static char b12[] = "b12";
            static char b13[] = "b13"; static char b14[] = "b14"; static char b15[] = "b15";
            static char b16[] = "b16"; static char b17[] = "b17"; static char b18[] = "b18";
            static char b19[] = "b19"; static char b20[] = "b20"; static char b21[] = "b21";
            static char b22[] = "b22"; static char b23[] = "b23"; static char b24[] = "b24";
            static char b25[] = "b25"; static char b26[] = "b26"; static char b27[] = "b27";
            static char b28[] = "b28"; static char b29[] = "b29"; static char b30[] = "b30";
            static char b31[] = "b31";
            // 32 条参数 + 终止 NULL：数组 33 格，最后一格是 NULL。
            static char* av32[33] = { a0s, b1, b2, b3, b4, b5, b6, b7, b8, b9, b10,
                                      b11, b12, b13, b14, b15, b16, b17, b18, b19, b20,
                                      b21, b22, b23, b24, b25, b26, b27, b28, b29, b30, b31 };
            (void)usr::sys4(usr::Nr_execve, reinterpret_cast<u64>("/bin/echo"),
                            reinterpret_cast<u64>(av32), 0, 0);
            usr::write_str("t22: MISS exec argv32\n");
            (void)usr::sys1(usr::Nr_exit_group, 51);
        }
        u64 st = 0;
        (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid),
                        reinterpret_cast<u64>(&st), 0, 0);
        usr::write_str("t22: argv32 子进程 exit=");
        usr::write_num((st >> 8) & 0xFF);
        usr::write_str("\n");
        // `echo` 的退出码按设计就是 7（`make test` 的 `code=7` 判据用的就是它），
// 所以这里判"它跑起来了"而不是"退出码 0"；真正的证据是门禁 grep 的那行 argv 回显
// （32 条一条不少）。
        usr::write_str((st >> 8) == 7 ? "t22: T22-OK-ARGV32\n" : "t22: MISS argv32\n");
    }

    // ---- argv 条数超限：日志必须说清是哪一侧越界 ----
// 34 条（前 33 格都不是 NULL），回 -E2BIG。O1 要求内核日志那一行能直接读出
// "是条数太多还是单条太长"，所以除了单条太长那侧（在上一块里，标记是 `T20-OK-E2BIG`）
// 这里再补条数那侧，并且门禁 grep 日志原文。
// 标记是 `T22-OK-ARGC-MANY`。
    {
        const i64 kid = usr::sys0(usr::Nr_clone);
        if (kid == 0) {
            static char c0s[] = "echo";
            static char p1[] = "p";
            // 34 格非 NULL（数组 35 格，最后一格隐式为 nullptr）：
// 内核读满 32 条之后去探第 33 格，那里不是 NULL，判条数超限。
// 探这一格而不是"数满 32 就报错"，是为了让"32 条 + NULL"这种合法长度不被误拒。
// 另一侧（恰好 32 条要接受）由上一块的 ARGV32 标记承担（@see Makefile 的 test-l2 段）。
            static char* a34[35] = { c0s, p1, p1, p1, p1, p1, p1, p1, p1, p1, p1, p1,
                                     p1, p1, p1, p1, p1, p1, p1, p1, p1, p1, p1, p1,
                                     p1, p1, p1, p1, p1, p1, p1, p1, p1, p1 };
            const i64 rc = usr::sys4(usr::Nr_execve, reinterpret_cast<u64>("/bin/echo"),
                                     reinterpret_cast<u64>(a34), 0, 0);
            usr::write_str("t22: 34 条 argv 的 execve 返回=");
            usr::write_num(static_cast<u64>(rc));
            usr::write_str("\n");
            usr::write_str(rc == -7 ? "t22: T22-OK-ARGC-MANY\n" : "t22: MISS argc-many\n");
            (void)usr::sys1(usr::Nr_exit_group, 0);
        }
        u64 st = 0;
        (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid),
                        reinterpret_cast<u64>(&st), 0, 0);
    }

    v14c_tests();
// 最后跑第三波那一段：它的 chdir 会改 cwd，所以必须排在所有相对路径判据之后。
    (void)usr::sys1(usr::Nr_exit, 0);
    for (;;) { }
}
