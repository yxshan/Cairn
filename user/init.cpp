/* V10 的验收程序：**fork + exec + wait**。
 *
 *   init ──clone()──┬── 父：wait4() 收回子进程，打印它的退出码
 *                   └── 子：execve("/bin/echo") → echo 打印后以**码 7** 退出
 *
 * 父进程打印出 `code=7` 就是全链路的证据：clone 复制了地址空间、
 * execve 换掉了程序、wait4 把退出码传了回来。*/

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

/* 用户提供的**蹦床**：处理器 return 之后落到这里，它负责 `rt_sigreturn`。
 * 与 Linux 的 `sa_restorer` 同一个角色（riscv64 上 glibc 也是这么做的）。 */
extern "C" void sig_restorer() noexcept;

/* 用户处理器。参数是信号号（内核放在 `a0`）。 */
extern "C" void on_usr2(int s) noexcept
{
    usr::write_str("sig3: **handler ran**, sig=");
    usr::write_num(static_cast<u64>(s));
    usr::write_str("\n");
}

inline u32 rd32(const u8* p) noexcept
{
    return static_cast<u32>(p[0]) | (static_cast<u32>(p[1]) << 8) |
           (static_cast<u32>(p[2]) << 16) | (static_cast<u32>(p[3]) << 24);
}

/* `memset`/`memcpy` 已抽到 `user/rt.cpp`（所有用户程序共享）。*/

extern "C" void sig_restorer() noexcept
{
    (void)usr::sys0(usr::Nr_rt_sigreturn);      // 信号返回的**唯一**路径
    for (;;) { }
}

/* 信号测试单独成一个**外部链接**的函数 —— 不让优化器把它当成
 * `_start` 里某段流程的一部分（M0-17 实测：内联在同一函数里时整块被删掉，
 * 而块里明明有 `asm volatile`）。 */
extern "C" void signal_tests() noexcept
{
    /* ---- V13/A1：信号（三种场景）---- */
    {
        /* 场景 1：**默认动作** —— 杀掉一个死循环的子进程 */
        {
            const i64 kid = usr::sys0(usr::Nr_clone);
            if (kid == 0) { for (;;) { (void)usr::sys0(usr::Nr_sched_yield); } }

            (void)usr::sys3(usr::Nr_kill, static_cast<u64>(kid), usr::SIGTERM, 0);
            u64 st = 0;
            const i64 got = usr::sys4(usr::Nr_wait4, static_cast<u64>(kid),
                                      reinterpret_cast<u64>(&st), 0, 0);
            usr::write_str("sig1: reaped="); usr::write_num(static_cast<u64>(got));
            usr::write_str(" status="); usr::write_num(st);
            usr::write_str(st == usr::SIGTERM ? " -> KILLED BY SIGTERM\n" : " -> WRONG\n");
        }

        /* 场景 2：**SIG_IGN** —— 子进程忽略，然后活下来 */
        {
            const i64 kid = usr::sys0(usr::Nr_clone);
            if (kid == 0) {
                usr::Sigaction sa{};
                sa.handler = usr::SIG_IGN;
                (void)usr::sys4(usr::Nr_rt_sigaction, usr::SIGUSR1,
                                reinterpret_cast<u64>(&sa), 0, 0);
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

        /* 场景 3：**处理器 + rt_sigreturn** —— 信号返回的唯一路径 */
        {
            const i64 kid = usr::sys0(usr::Nr_clone);
            if (kid == 0) {
                usr::Sigaction sa{};
                sa.handler = reinterpret_cast<u64>(&on_usr2);
                sa.restorer = reinterpret_cast<u64>(&sig_restorer);
                (void)usr::sys4(usr::Nr_rt_sigaction, usr::SIGUSR2,
                                reinterpret_cast<u64>(&sa), 0, 0);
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

/* ★ B1：入口真的收 `argc`/`argv` 了。
 * 内核按 RISC-V ELF psABI 把它们放在 `a0`/`a1`（栈顶也摆了同一份）。 */
extern "C" void _start(long argc, char** argv) noexcept
{
    (void)argc; (void)argv;   // init 自己不读参数（由 /bin/echo 读）
    /* ---- V13：**SCM_RIGHTS —— fd 跨越主体传递**（判据的后一半）----
     *
     * 关键设计：**子进程从来没有打开过 `/hello.txt`**。
     * 它只能用**从套接字收到的那一个 fd** 去读。读出来了，
     * 就说明这个能力真的跨过了主体边界（C2 途径 ③）。 */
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

            /* 子进程比父进程先跑 ⇒ 队列还是空的。v1 的 `recvmsg` 不阻塞，
             * 所以"等"= **让出后重试**（`sched_yield`）。 */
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

    /* ★★ P0-6：**恶意用户程序**（`待完成清单 §3` 的 V8 行早就点了"恶意用户程序没跑过"）。
     *   内核不得靠 `sstatus.SUM` 兜底 —— 它管的是"U=1 的页能否被 S 模式访问"，
     *   而 U=0 的内核页**本来就允许 S 模式访问**。旧实现里 `read` 完全不校验 `a1`，
     *   于是一条系统调用就能让内核按用户给的地址写内核内存。
     *   这里三条都要：① 内核地址 → `-EFAULT`；② 用户窗口内**未映射**的地址 → `-EFAULT`；
     *   ③ 合法地址**仍然要成功**（否则门禁把好路径也挡了，那是另一种自欺）。 */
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

    /* ---- B2：目录列举 ----
     * `ls` 已经能正确列出 initramfs（实测：`bin/`、`init`、`memtest`、`hello.txt`），
     * 但**暂时不放进这个流程** —— 它会让 `init` 的 `_start` 栈更深，
     * 从而触发一个尚未解决的缺陷：入口的 `sp` 比 `&argc` 高 16 字节，
     * 深栈程序会把参数块的**头两个 slot**（`argc` / `argv[0]`）压掉。
     * 见 docs/v1/待完成清单.md §2.5。修好之后再把它接回门禁。 */

    usr::write_str("init: start\n");

    /* ---- V13：pipe2（判据的**前一半**）---- */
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
        /* 空管道读一次必须是 0（POSIX 语义，不是错误）—— 这里先确认它**不**返回数据 */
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

        /* 这一块原来写着"读空之后再读一次仍然是 0（POSIX 语义，不是错误）"——那句是错的：
         * 此刻同一进程的写端 `fds[1]` 还开着，POSIX 下这个 `read` 应当阻塞（既不回 0 也不回
         * 错）。它之所以"通过"，只因为老实现"让出 2 万次就按 EOF 返回 0"；把上界改成 1
         * 它照样通过，所以它没有在测任何阻塞语义，反而掩盖了慢生产者丢数据这件事。
         *
         * 改成三条判据，每条一个明确期望、每条一个标记（标记只在成立时打）： */
        {
            /* ① 写端已关时立刻回 0（真 EOF；不是靠上界，也不是挂住） */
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
            /* "立刻" = 远小于超时档（30 s = 3e8 tick）；给 1 秒的宽限 */
            if (r1 == 0 && (t1 - t0) < 10'000'000ull) {
                usr::write_str("t20: T20-OK-EOF-CLOSED\n");
            } else {
                usr::write_str("t20: MISS eof-closed\n");
            }
            (void)usr::sys1(usr::Nr_close, fds[0]);
        }

        /* ② 写端活着、数据稍后才到时 `read` 必须一直等到数据（本次修复的要害） */
        {
            u32 p2[2] = { 0, 0 };
            if (usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(p2), 0) != 0) {
                usr::write_str("t20: MISS pipe2(block-wait)\n");
            } else {
                const i64 kid = usr::sys0(usr::Nr_clone);
                if (kid == 0) {
                    (void)usr::sys1(usr::Nr_close, p2[0]);
                    /* 200 ms：写者比读者的第一次读晚到，走"空 + 有写端"那条路径 */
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

        /* ③ 僵尸写端不算活写端，回 0（不挂住） */
        {
            u32 p3[2] = { 0, 0 };
            if (usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(p3), 0) != 0) {
                usr::write_str("t20: MISS pipe2(zombie)\n");
            } else {
                const i64 kid = usr::sys0(usr::Nr_clone);
                if (kid == 0) {
                    (void)usr::sys1(usr::Nr_close, p3[0]);
                    /* 立刻退出，但持有写端：进程变僵尸后它的 fd 表还没回收 */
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

    /* ---- V11：open / read / close（判据的**用户侧一半**）---- */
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
        /* 去掉结尾的换行，让输出整齐 */
        if (n > 0 && buf[n - 1] == '\n') { buf[n - 1] = 0; }
        usr::write_str("file: read \"");
        usr::write_str(buf);
        usr::write_str("\"\n");

        /* 再读一次必须是 0（到末尾了）—— 这是 POSIX 的语义，不是错误 */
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

    if (pid == 0) {
        /* ---- 子进程 ---- */
        usr::write_str("child: execve\n");
        /* ★ B1：这次**真的**把 argv 传过去 */
        /* ★ B1：`argv` 的代码留着，但**暂不启用** —— 实测发现入口的 `a0`/`a1`
         *   到达用户时是反的（用户把 `argc` 当成了 `argv`，崩在 `stval=0x2`）。
         *   内核侧 `push_arg_block` 算出来的值经打印确认**完全正确**，
         *   所以问题在陷入返回路径或入口约定上。修好再打开这两行。 */
        /* **静态**存储：栈上局部数组会被压坏（见 docs/v1/待完成清单.md §2.4） */
        char a0s[] = "echo";
        char a1s[] = "hello-from-execve";
        char* av[3] = { a0s, a1s, nullptr };

        /* 探针已取下（结论见 docs/v1/待完成清单.md §2.4） */
        /* ★ t6：先 execve 到 `/bin/fp`（ADR-0020 的 U 态浮点验收），由它验证
         *   FP 算术 / f8+fcsr 跨 trap / fork 继承 / **exec 重置**，然后把这里给的 argv
         *   **原样转发**给 `/bin/chain`。
         *   `/bin/chain` 再在**同一个进程里**做第 2 次 execve 到 `/bin/echo`。
         *   为什么需要 chain 这一跳（不能省）：trap 栈越界写的是 trap 栈页下面那一帧，
         *   而那一帧只有在**本进程自己做过一次 execve、把它交出帧池之后**才可能变成
         *   新地址空间的页表 —— 也就是只有"连续两次 execve"才真正压到那条路径。
         *   见 `proc.hpp` 的 `Trap_stack_pages` 与 `user/chain.cpp`。 */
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

    usr::write_str("parent: reaped=");
    usr::write_num(static_cast<u64>(reaped));
    usr::write_str(" code=");
    usr::write_num((status >> 8) & 0xFF);       // POSIX 的 wait 状态编码
    usr::write_str("\n");

    /* ---- ★ V14/B3-1：系统调用的**独立语义验收**（`/bin/b3`）----
     * 它逐个编号给出可判别判据（不是"代码里写了 case"）。与 busybox 的
     * `ENOSYS` 报告互为交叉证据：busybox 说"谁被调到"，它说"语义对不对"。 */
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

    /* ---- ★ F1（t8 的 blocker）回归判据：U 态故障只杀该进程 ---- */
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

    /* ---- ★ V14/B6：把 t2 交付的**静态 busybox 真跑起来** ----
     *
     * 方法是标准文档 §2.2 明写的：**不要预先猜缺什么** —— 让 busybox 自己报
     * `ENOSYS nr=N`，那个数字就是下一个要补的系统调用。
     * 第一个命令用 `sh -c 'echo hi'`（B3-1 的最小判据）。
     *
     * 注意这是一次**独立**的 fork/exec：前面的 argv 门禁与两次 execve 链不受影响。 */
    {
        const i64 kid = usr::sys0(usr::Nr_clone);
        if (kid < 0) {
            usr::write_str("busybox: clone FAILED rc=");
            usr::write_num(static_cast<u64>(kid));
            usr::write_str("\n");
        }
        if (kid == 0) {
            /* 静态存储：用户程序不能有 `.bss`（`user.ld` 的 ASSERT 钉住），
             * 而这些是**常量初始化** ⇒ 落在 `.data`，合法。 */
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

    /* ---- ★ V14/B6：一个**基础 applet**（不是 sh 的内建）----
     * `busybox uname -m` 会把 argv 分派到 `uname` applet ⇒ 走我们新实现的
     * `uname(160)`（合成视图），输出 `riscv64`。
     * 与上一条的区别：上一条只到 `sh` 的内建 `echo`，这一条**真的换了 applet**。 */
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

    /* ---- 可写文件系统的四条重定向判据，动作经真实 busybox 的 sh 执行 ----
     *
     * 分工：shell 只负责做动作（`>`、`>>`、`touch`），内容由 init 自己读回来逐字节比对。
     * 这样分工是因为本内核的管道是非阻塞的，shell 的命令替换会在子进程写入之前读到 0，
     * 判定放在 shell 里就不可靠（那是管道阻塞语义缺失的症状，留给第三波）；
     * 而"写"这件事仍然必须由 busybox 的 sh 真实发起，这是判据的要害。
     * 每条脚本都短于 128 字节（单条 argv 字符串的上限）。 */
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
            /* 成功才打带 T16-OK 的标记；失败打另一种字符串 ——
             * 失败信息里绝不能出现标记本身，否则门禁的 grep 会被自己的失败信息喂饱，
             * 那条门禁就永远红不了（等于没判）。 */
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

    /* 再直接问一次 `utimensat`：`busybox touch` 在这一步失败时也可能以 0 退出，
     * 所以"系统调用真的存在且回 0"必须自己单独判，不能靠 shell 的退出码 ——
     * 否则这条门禁永远红不了，等于没有判。 */
    {
        const i64 ut = usr::sys4(usr::Nr_utimensat, static_cast<u64>(-100),
                                 reinterpret_cast<u64>("/f1"), 0, 0);
        usr::write_str(ut == 0 ? "t16: T16-OK-UTIM\n" : "t16: MISS utimensat\n");
    }

    /* ---- 时间戳必须"写得进、读得回"（否则 utimensat 就是假成功）----
     *
     * 写一个已知的 mtime，再用两条独立路径读回来比对：`fstat` 与 `newfstatat`。
     * 两条都等于那个已知值才算过 —— 只到"系统调用返回 0"不算，那正是上一版的错。 */
    {
        static u8 ts[32] = { ' ' };
        const u64 known = 1700000000ull;
        /* 两项 `timespec`（每项 tv_sec + tv_nsec，各 8 字节小端）：atime 与 mtime 都写同一个值。
         * 逐字节算出来，别手写十进制"看起来像"的字节 —— 第一版就是那么错的。 */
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
        /* 小端读 u64：init 里没有探针那套 `rd64`，就地写一个。 */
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

    /* ---- 长脚本：单条 argv 不能再被截断（`sh` 要能跑真实脚本）----
     *
     * 脚本长于 155 字节，末尾才打标记：截断的话标记不会出现。 */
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

    /* ---- 命令替换：`$( )` 必须真的拿到子进程的输出 ----
     *
     * 这要求通道读有阻塞语义（空且仍有写端时让出重试，写端关完才是 EOF）。 */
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

    /* ---- 慢生产者的命令替换 ----
     *
     * 上面那条 CMDSUB 判据用的是 `busybox echo abc`：它在 subshell 的第一次 `read` 之前
     * 就把数据写好了，所以从不走"空 + 有写端就该等"那条路径。把通道读退回非阻塞
     * （也就是那个缺陷本身）之后，那条门禁照样全绿 —— 它测不到阻塞语义。
     * 这里用 `sleep 1` 把写者推到读者的第一次读之后，才真正测到。 */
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

    /* ---- 超长 argv 不得静默截断 ----
     *
     * 修前 1079 字节的脚本（超过 `Arg_max_len` = 1024）：第一段照跑、末尾命令无声消失。
     * 修后 `execve` 回 `-E2BIG`(-7)，子进程能把这个明确结果打出来（标记只在拿到 -7 时打）。 */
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

    /* ---- argv 条数不得静默丢 ----
     *
     * 修前条数上限是 8：`/bin/echo` 带 10 个参数只回显 7 个（内核日志是 `argc=8`）。
     * 现在是 32，且超过 32 会回 `-E2BIG` 而不是无声丢掉。
     * 这条判据的证据行就是 `echo` 自己打印的整行 argv（门禁 grep 它）。 */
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

    (void)usr::sys1(usr::Nr_exit, 0);
    for (;;) { }
}
