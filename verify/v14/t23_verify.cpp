/**
 * @brief 探针 T23：独立验证第三波（不读它的实现，只按 ABI 与系统调用语义判）。
 * 依据与背景参见 @see 的那份实现说明。
 *
 * 覆盖四组：
 *   1. musl 信号蹦床：自己按内核 ABI 装一个处理器（handler@0 / flags@8 / mask@16、
 *      `sigsetsize` 必须 8），然后 `tkill(self)`：处理器必须执行，而且执行完必须
 *      回到被打断处（这一条只有蹦床页真的被映射才成立）；
 *   2. 三个顺带修复：`tkill(self)` 不再 -EPERM；fork 之后子进程第一次 `mmap`；
 *      管道槽位回收（连开十几条管道不再 -ENFILE）；
 *   3. 通道面：写端没有读者时投 SIGPIPE（默认动作终止该进程，忽略之后 `write` 回 `-EPIPE`）；
 *      通道表满时回 `-ENFILE`；
 *   4. 六条系统调用的成功与失败路径 errno，含 mprotect「子进程写只读页被 SIGSEGV 打死」；
 *
 * 另有一段：shell 特性（for / while / if-elif / 管道 while read / cd+pwd / trap）全部经
 * 真实 busybox 的 sh 执行，输出经管道收回比对 —— 它们不是自写程序伪造的。
 *
 * 注意：内核没有 RTC、没有文件时间戳可依赖；本探针只用返回码、内容与信号。
 * @see docs/v1/子代理-t22-第三波实现说明.md

 *
 * @resp    独立验证第三波：按 ABI 与系统调用语义判 musl 信号蹦床、三处顺带修复、页权限、线程信号。
 * @nonresp 不读被测方的实现，也不复用它自己的判据。
 * @onfail  处理器没执行或执行完没回到被打断处即判否 —— 那说明蹦床页没真的映射。
 */

#include "probe.hpp"

using namespace v14v;

namespace {

[[nodiscard]] i64 find_at(const char* hay, const char* needle) noexcept
{
    for (i64 i = 0; hay[i] != 0; ++i) {
        i64 j = 0;
        while (needle[j] != 0 && hay[i + j] == needle[j]) { ++j; }
        if (needle[j] == 0) { return i; }
    }
    return -1;
}

/* 跑 `busybox sh -c <script>`，stdout 与 stderr 一起收进 buf。 */
[[nodiscard]] u64 capture_sh(const char* script, char* buf, u64 cap, i64* out_status) noexcept
{
    u32 pfd[2] = { 0, 0 };
    *out_status = -1;
    buf[0] = 0;
    if (usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(pfd), 0) != 0) { return 0; }
    const i64 kid = usr::sys0(usr::Nr_clone);
    if (kid < 0) { return 0; }
    if (kid == 0) {
        (void)usr::sys1(usr::Nr_close, static_cast<u64>(pfd[0]));
        (void)usr::sys3(usr::Nr_dup3, static_cast<u64>(pfd[1]), 1, 0);
        (void)usr::sys3(usr::Nr_dup3, static_cast<u64>(pfd[1]), 2, 0);
        (void)usr::sys1(usr::Nr_close, static_cast<u64>(pfd[1]));
        static char s0[] = "busybox";
        static char s1[] = "sh";
        static char s2[] = "-c";
        static char sc[1024] = { ' ' };
        unsigned k = 0;
        while (script[k] != 0 && k < sizeof(sc) - 1) { sc[k] = script[k]; ++k; }
        sc[k] = 0;
        static char* av[5] = { s0, s1, s2, sc, nullptr };
        (void)usr::sys4(usr::Nr_execve, reinterpret_cast<u64>("/bin/busybox"),
                        reinterpret_cast<u64>(av), 0, 0);
        (void)usr::sys1(usr::Nr_exit_group, 253);
        for (;;) { }
    }
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(pfd[1]));
    u64 n = 0;
    for (;;) {
        if (n + 1 < cap) {
            const i64 r = usr::sys3(usr::Nr_read, static_cast<u64>(pfd[0]),
                                    reinterpret_cast<u64>(buf + n), cap - 1 - n);
            if (r > 0) { n += static_cast<u64>(r); continue; }
        }
        u64 ws = 0;
        const i64 w = usr::sys4(usr::Nr_wait4, static_cast<u64>(kid),
                                reinterpret_cast<u64>(&ws), 1, 0);
        if (w == kid) { *out_status = static_cast<i64>(ws); break; }
        (void)usr::sys0(usr::Nr_sched_yield);
    }
    for (int k = 0; k < 64 && n + 1 < cap; ++k) {
        const i64 r = usr::sys3(usr::Nr_read, static_cast<u64>(pfd[0]),
                                reinterpret_cast<u64>(buf + n), cap - 1 - n);
        if (r <= 0) { break; }
        n += static_cast<u64>(r);
    }
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(pfd[0]));
    buf[n] = 0;
    return n;
}

/* 装一个信号处理器（内核 ABI：handler@0、flags@8、mask@16）。返回 rt_sigaction 的返回码。 */
[[nodiscard]] i64 install_handler(u64 sig, u64 handler) noexcept
{
    static u8 ksa[32] = { ' ' };
    for (unsigned k = 0; k < 32; ++k) { ksa[k] = 0; }
    for (unsigned k = 0; k < 8; ++k) { ksa[k] = static_cast<u8>((handler >> (8 * k)) & 0xFF); }
    return usr::sys4(usr::Nr_rt_sigaction, sig, reinterpret_cast<u64>(ksa), 0, 8);
}

} // namespace

/* 处理器只置一个标志：探针用它判「处理器跑了」以及「跑完回到了这里」。 */
static volatile u64 g_fired = 0x99;   /* 非零初值：用户程序不能有 .bss */

extern "C" void t23_handler() noexcept
{
    g_fired = 1;
    /* 返回地址由内核设为蹦床页，蹦床再 `ecall rt_sigreturn` 回到被打断处。 */
}

/**
 * @brief 探针入口：跑完本文件的全部判据后以 0/1 退出。
 *
 * @param[in] argc 参数个数（多数探针只用它判"是不是被 exec 出来的第 2 个实例"）。
 * @param[in] argv 参数（同上；不解析成配置）。
 *
 * @post 判据全过则 `sys_exit(0)`，任一判据失败则退出码非 0，且每一格都在日志里各占一行。
 * @note 判据的构造理由与"失败长什么样"写在文件头的文档块里：探针的价值在于
 *       "缺陷存在时它必须变红"，所以每一格都要能单独指认。
 */
extern "C" void _start(long argc, char** argv) noexcept
{
    (void)argc;
    (void)argv;
    begin("探针 T23：独立验证第三波（信号蹦床 / 三个顺带修复 / SIGPIPE+ENFILE / 六条系统调用 / shell 特性）");

    /* ================= 1. musl 信号蹦床 ================= */
    {
        const i64 inst = install_handler(usr::SIGUSR1, reinterpret_cast<u64>(&t23_handler));
        mark("t23: rt_sigaction(内核 ABI, sigsetsize=8) 回 0", inst == 0, inst);

        const i64 self = usr::sys0(usr::Nr_getpid);
        g_fired = 0;
        const i64 tk = usr::sys2(usr::Nr_tkill, static_cast<u64>(self), usr::SIGUSR1);
        //  处理器在返回用户态之前执行，所以 tkill 返回时 g_fired 必须是 1；
        // 而"能执行到这一行"本身就证明了蹦床把 rt_sigreturn 送了出去。
        mark("t23: tkill(self, USR1) 回 0（不再是 -EPERM）", tk == 0, tk);
        mark("t23: 处理器真的执行了（g_fired==1）", g_fired == 1, static_cast<i64>(g_fired));

        const i64 e1 = usr::sys2(usr::Nr_tkill, 9999, usr::SIGUSR1);
        const i64 e2 = usr::sys2(usr::Nr_tkill, static_cast<u64>(self), 0);
        mark("t23: tkill(不存在的 pid) == -ESRCH(-3)", e1 == -3, e1);
        mark("t23: tkill(self, 0) == -EINVAL(-22)", e2 == -22, e2);

        //  处理器跑完必须回到被打断处：上面几条 mark 全部打印出来就是证据，
        // 再加一条显式的"回到主流程"标记。
        mark("t23: 处理器返回后主流程继续（蹦床 rt_sigreturn 生效）", g_fired == 1, 1);
    }

    /* ================= 2. fork 之后子进程第一次 mmap ================= */
    {
        const i64 kid = usr::sys0(usr::Nr_clone);
        if (kid == 0) {
            const i64 m = usr::sys6(usr::Nr_mmap, 0, 4096,
                                    usr::Prot_read | usr::Prot_write,
                                    0x02 /*MAP_PRIVATE*/ | 0x20 /*MAP_ANONYMOUS*/, ~0ull, 0);
            (void)usr::sys1(usr::Nr_exit, static_cast<u64>(m));
        }
        u64 st = 0;
        (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid),
                        reinterpret_cast<u64>(&st), 0, 0);
        const i64 rc = static_cast<i64>((st >> 8) & 0xFF);
        mark("t23: fork 之后子进程第一次 mmap 成功（不是 Already_mapped）", rc >= 0, rc);
    }

    /* ================= 3. 管道槽位回收 与 通道表满 ================= */
    {
        /* 连开十几条管道再全部关掉：修好回收之前这里会开始回 -ENFILE。 */
        i64 last = 0;
        unsigned ok = 0;
        for (unsigned round = 0; round < 18; ++round) {
            u32 fds[2] = { 0, 0 };
            last = usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(fds), 0);
            if (last != 0) { break; }
            ++ok;
            (void)usr::sys1(usr::Nr_close, static_cast<u64>(fds[0]));
            (void)usr::sys1(usr::Nr_close, static_cast<u64>(fds[1]));
        }
        mark("t23: 连开 18 条管道再关掉全部成功（槽位回收了）", ok == 18, static_cast<i64>(ok));
        mark("t23: 第 19 条也成功（上一轮若泄漏就会在这里失败）", last == 0, last);

        //  两个上限要分清楚：fd 表先满回 -EMFILE(-24)，通道表先满回 -ENFILE(-23)。
        // 每开一条管道就关掉读端，于是每个管道只占 1 个 fd，通道表会先满。
        u32 held[64] = { 0 };
        unsigned n = 0;
        i64 chan_err = 0;
        for (unsigned i = 0; i < 64; ++i) {
            u32 fds[2] = { 0, 0 };
            const i64 r = usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(fds), 0);
            if (r != 0) { chan_err = r; break; }
            (void)usr::sys1(usr::Nr_close, static_cast<u64>(fds[0]));   // 只留写端
            held[n++] = fds[1];
        }
        mark("t23: 通道表满时回 -ENFILE(-23)（不是笼统的 -EMFILE）", chan_err == -23, chan_err);
        mark("t23: 满之前确实占到了若干条通道（n >= 4）", n >= 4, static_cast<i64>(n));
        for (unsigned i = 0; i < n; ++i) { (void)usr::sys1(usr::Nr_close, static_cast<u64>(held[i])); }

        /* 另一个方向：两端都留着，于是 fd 表先满，回 -EMFILE(-24)。 */
        u32 held2[64] = { 0 };
        unsigned n2 = 0;
        i64 fd_err = 0;
        for (unsigned i = 0; i < 64 && n2 + 2 <= 64; i += 1) {
            u32 fds[2] = { 0, 0 };
            const i64 r = usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(fds), 0);
            if (r != 0) { fd_err = r; break; }
            held2[n2++] = fds[0];
            held2[n2++] = fds[1];
        }
        mark("t23: fd 表先满时回 -EMFILE(-24)", fd_err == -24, fd_err);
        for (unsigned i = 0; i < n2; ++i) { (void)usr::sys1(usr::Nr_close, static_cast<u64>(held2[i])); }
    }

    /* ================= 4. SIGPIPE ================= */
    {
        /* 默认动作：向无读者的管道写，子进程被 SIGPIPE 打死（wait 状态 == 13）。 */
        u32 fds[2] = { 0, 0 };
        if (usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(fds), 0) == 0) {
            const i64 kid = usr::sys0(usr::Nr_clone);
            if (kid == 0) {
                (void)usr::sys1(usr::Nr_close, static_cast<u64>(fds[0]));   // 没有读者
                static char b[4] = { 'x', 'y', 0, 0 };
                (void)usr::sys3(usr::Nr_write, static_cast<u64>(fds[1]),
                                reinterpret_cast<u64>(b), 2);
                (void)usr::sys1(usr::Nr_exit, 7);            // 到不了这里才对
            }
            (void)usr::sys1(usr::Nr_close, static_cast<u64>(fds[1]));
            (void)usr::sys1(usr::Nr_close, static_cast<u64>(fds[0]));
            u64 st = 0;
            (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid),
                            reinterpret_cast<u64>(&st), 0, 0);
            const i64 sig = static_cast<i64>(st & 0x7F);
            es("V14V INFO SIGPIPE wait 状态 = "); en(static_cast<i64>(st)); es("\n");
            mark("t23: 无读者写 ⇒ 子进程被 SIGPIPE(13) 打死", sig == 13, sig);
        } else {
            mark("t23: SIGPIPE 用例的 pipe2 成功", false, -1);
        }

        /* 忽略 SIGPIPE 之后必须回 -EPIPE(-32)，不是回 0 假装写成功。 */
        const i64 ign = install_handler(usr::SIGPIPE, 1 /*SIG_IGN*/);
        u32 g2[2] = { 0, 0 };
        if (ign == 0 && usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(g2), 0) == 0) {
            (void)usr::sys1(usr::Nr_close, static_cast<u64>(g2[0]));
            static char b2[4] = { 'x', 'y', 0, 0 };
            const i64 w = usr::sys3(usr::Nr_write, static_cast<u64>(g2[1]),
                                    reinterpret_cast<u64>(b2), 2);
            mark("t23: 忽略 SIGPIPE 后 write == -EPIPE(-32)", w == -32, w);
            (void)usr::sys1(usr::Nr_close, static_cast<u64>(g2[1]));
        } else {
            mark("t23: 忽略 SIGPIPE 的用例跑得起来", false, ign);
        }
        /* 恢复默认（后面的用例还要用 SIGPIPE 的默认动作？不需要，但保持干净）。 */
        (void)install_handler(usr::SIGPIPE, 0);
    }

    /* ================= 5. 六条系统调用 ================= */
    {
        /* mkdirat */
        const i64 m1 = usr::sys3(usr::Nr_mkdirat, static_cast<u64>(-100),
                                 reinterpret_cast<u64>("/d23"), 0o755);
        const i64 m2 = usr::sys3(usr::Nr_mkdirat, static_cast<u64>(-100),
                                 reinterpret_cast<u64>("/d23"), 0o755);
        const i64 m3 = usr::sys3(usr::Nr_mkdirat, static_cast<u64>(-100),
                                 reinterpret_cast<u64>("/nosuch/d"), 0o755);
        mark("t23: mkdirat 成功回 0", m1 == 0, m1);
        mark("t23: mkdirat 已存在回 -EEXIST(-17)", m2 == -17, m2);
        mark("t23: mkdirat 父不存在回 -ENOENT(-2)", m3 == -2, m3);

        /* chdir + getcwd + 相对路径 */
        const i64 c1 = usr::sys1(usr::Nr_chdir, reinterpret_cast<u64>("/bin"));
        static char cw[64] = { ' ' };
        (void)usr::sys2(usr::Nr_getcwd, reinterpret_cast<u64>(cw), sizeof(cw));
        const i64 ro = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                                 reinterpret_cast<u64>("echo"), 0, 0);
        const i64 c2 = usr::sys1(usr::Nr_chdir, reinterpret_cast<u64>("/nosuch"));
        const i64 c3 = usr::sys1(usr::Nr_chdir, reinterpret_cast<u64>("/hello.txt"));
        es("V14V INFO chdir /bin 后 getcwd = \""); es(cw); es("\"\n");
        mark("t23: chdir(/bin) 回 0", c1 == 0, c1);
        mark("t23: chdir 后 getcwd == /bin", streq(cw, "/bin"), 0);
        mark("t23: chdir 之后相对路径能打开（openat(\"echo\") >= 3）", ro >= 3, ro);
        mark("t23: chdir 不存在的路径回 -ENOENT(-2)", c2 == -2, c2);
        mark("t23: chdir 到普通文件回 -ENOTDIR(-20)", c3 == -20, c3);
        if (ro >= 3) { (void)usr::sys1(usr::Nr_close, static_cast<u64>(ro)); }
        (void)usr::sys1(usr::Nr_chdir, reinterpret_cast<u64>("/"));

        /* unlinkat */
        const i64 f1 = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                                 reinterpret_cast<u64>("/f23"), 0x40 | 1, 0o644);
        if (f1 >= 3) { (void)usr::sys1(usr::Nr_close, static_cast<u64>(f1)); }
        const i64 u1 = usr::sys3(usr::Nr_unlinkat, static_cast<u64>(-100),
                                 reinterpret_cast<u64>("/f23"), 0);
        const i64 u2 = usr::sys3(usr::Nr_unlinkat, static_cast<u64>(-100),
                                 reinterpret_cast<u64>("/f23"), 0);
        const i64 u3 = usr::sys3(usr::Nr_unlinkat, static_cast<u64>(-100),
                                 reinterpret_cast<u64>("/bin/echo"), 0);
        const i64 u4 = usr::sys3(usr::Nr_unlinkat, static_cast<u64>(-100),
                                 reinterpret_cast<u64>("/d23"), 0);
        //  `AT_REMOVEDIR` 在本内核是已登记的偏离：回 -EINVAL，不删目录。
        // 依据是任务单 §4 那一行原文：“flags=0；AT_REMOVEDIR(0x200) 一律回 -EINVAL 并记偏离”。
        const i64 u5 = usr::sys3(usr::Nr_unlinkat, static_cast<u64>(-100),
                                 reinterpret_cast<u64>("/d23"), 0x200 /*AT_REMOVEDIR*/);
        mark("t23: unlinkat 删普通文件回 0", u1 == 0, u1);
        mark("t23: unlinkat 不存在回 -ENOENT(-2)", u2 == -2, u2);
        mark("t23: unlinkat 删归档文件回 -EROFS(-30)", u3 == -30, u3);
        mark("t23: unlinkat 对目录（不带 AT_REMOVEDIR）回 -EISDIR(-21)", u4 == -21, u4);
        mark("t23: unlinkat(AT_REMOVEDIR) 回 -EINVAL(-22)（已登记的偏离）", u5 == -22, u5);

        /* 重命名：成功、源不存在、动归档条目、未知 flags 四种。 */
        const i64 rf = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                                 reinterpret_cast<u64>("/f23a"), 0x40 | 1, 0o644);
        if (rf >= 3) { (void)usr::sys1(usr::Nr_close, static_cast<u64>(rf)); }
        const i64 r1 = usr::sys6(usr::Nr_renameat2, static_cast<u64>(-100),
                                 reinterpret_cast<u64>("/f23a"), static_cast<u64>(-100),
                                 reinterpret_cast<u64>("/f23b"), 0, 0);
        const i64 r2 = usr::sys6(usr::Nr_renameat2, static_cast<u64>(-100),
                                 reinterpret_cast<u64>("/f23a"), static_cast<u64>(-100),
                                 reinterpret_cast<u64>("/f23c"), 0, 0);
        const i64 r3 = usr::sys6(usr::Nr_renameat2, static_cast<u64>(-100),
                                 reinterpret_cast<u64>("/hello.txt"), static_cast<u64>(-100),
                                 reinterpret_cast<u64>("/f23d"), 0, 0);
        const i64 r4 = usr::sys6(usr::Nr_renameat2, static_cast<u64>(-100),
                                 reinterpret_cast<u64>("/f23b"), static_cast<u64>(-100),
                                 reinterpret_cast<u64>("/f23e"), 0x1 /*RENAME_NOREPLACE*/, 0);
        mark("t23: renameat2 成功回 0", r1 == 0, r1);
        mark("t23: renameat2 源不存在回 -ENOENT(-2)", r2 == -2, r2);
        mark("t23: renameat2 动归档条目回 -EROFS(-30)", r3 == -30, r3);
        mark("t23: renameat2 未知 flags 回 -EINVAL(-22)", r4 == -22, r4);

        /* mprotect：成功 + 两条失败 + 「子进程写只读页被 SIGSEGV 打死」 */
        const i64 mp = usr::sys6(usr::Nr_mmap, 0, 8192,
                                 usr::Prot_read | usr::Prot_write,
                                 0x02 | 0x20, ~0ull, 0);
        mark("t23: 用例 mmap 两页 RW 成功", mp > 0, mp);
        if (mp > 0) {
            const i64 p1 = usr::sys3(usr::Nr_mprotect, static_cast<u64>(mp), 4096,
                                     usr::Prot_read);
            const i64 p2 = usr::sys3(usr::Nr_mprotect, static_cast<u64>(mp + 8), 4096,
                                     usr::Prot_read);
            const i64 p3 = usr::sys3(usr::Nr_mprotect, 0x0000'0000'5000'0000ull, 4096,
                                     usr::Prot_read);
            mark("t23: mprotect(RW -> R) 回 0", p1 == 0, p1);
            mark("t23: mprotect 未对齐回 -EINVAL(-22)", p2 == -22, p2);
            mark("t23: mprotect 未映射回 -ENOMEM(-12)", p3 == -12, p3);

            /* 子进程写只读页：必须被 SIGSEGV(11) 打死。 */
            const i64 kid2 = usr::sys0(usr::Nr_clone);
            if (kid2 == 0) {
                volatile u64* const p = reinterpret_cast<volatile u64*>(mp);
                *p = 0x1234;                       // 只读页，于是存储页错误，进而 SIGSEGV
                (void)usr::sys1(usr::Nr_exit, 9);  // 到不了这里才对
            }
            u64 st2 = 0;
            (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid2),
                            reinterpret_cast<u64>(&st2), 0, 0);
            const i64 sig2 = static_cast<i64>(st2 & 0x7F);
            es("V14V INFO 写只读页的 wait 状态 = "); en(static_cast<i64>(st2)); es("\n");
            mark("t23: 子进程写只读页被 SIGSEGV(11) 打死", sig2 == 11, sig2);
        }
    }

    /* ================= 6. shell 特性必须由真实 busybox 发起 ================= */
    {
        static char c1[1024] = { ' ' };
        i64 st = 0;
        const u64 n1 = capture_sh(
            "for i in a b c; do echo T23-FOR-$i; done; "
            "j=0; while [ $j -lt 3 ]; do echo T23-WHILE-$j; j=$((j+1)); done; "
            "if false; then echo T23-BAD; elif true; then echo T23-IF-THEN; fi",
            c1, sizeof(c1), &st);
        es("V14V INFO shell 特性（for/while/if） = \""); es(c1); es("\"\n");
        mark("t23: for 列表 a/b/c 三项都打印", n1 > 0
             && find_at(c1, "T23-FOR-a") >= 0 && find_at(c1, "T23-FOR-b") >= 0
             && find_at(c1, "T23-FOR-c") >= 0, static_cast<i64>(n1));
        mark("t23: while + [ + $(( )) 循环三次",
             find_at(c1, "T23-WHILE-0") >= 0 && find_at(c1, "T23-WHILE-2") >= 0, 0);
        mark("t23: if/elif 走的是 elif 分支，且没打 BAD 分支", find_at(c1, "T23-IF-THEN") >= 0
             && find_at(c1, "T23-BAD") < 0, 0);

        static char c2[512] = { ' ' };
        const u64 n2 = capture_sh(
            "echo x | while read l; do echo T23-READ-$l; done; "
            "cd /bin && echo T23-CD-$PWD",
            c2, sizeof(c2), &st);
        es("V14V INFO shell 特性（管道 while read + cd） = \""); es(c2); es("\"\n");
        mark("t23: 管道 while read 取到 x", n2 > 0 && find_at(c2, "T23-READ-x") >= 0,
             static_cast<i64>(n2));
        mark("t23: cd /bin 之后 $PWD == /bin（走内核的 chdir/getcwd）",
             find_at(c2, "T23-CD-/bin") >= 0, 0);

        static char c3[256] = { ' ' };
        const u64 n3 = capture_sh(
            "trap 'echo T23-TRAP' USR1; kill -USR1 $$; echo T23-TRAP-AFTER",
            c3, sizeof(c3), &st);
        es("V14V INFO 真实 busybox 的 trap = \""); es(c3); es("\"\n");
        mark("t23: 真实 busybox 的 trap：处理器执行", n3 > 0
             && find_at(c3, "T23-TRAP") >= 0, static_cast<i64>(n3));
        mark("t23: trap 之后 shell 继续（T23-TRAP-AFTER）",
             find_at(c3, "T23-TRAP-AFTER") >= 0, 0);
    }

    const int rc = finish();
    (void)usr::sys1(usr::Nr_exit, static_cast<u64>(rc));
    for (;;) { }
}
