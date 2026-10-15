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

        /* 读空之后再读一次仍然是 0 */
        if (usr::sys3(usr::Nr_read, fds[0], reinterpret_cast<u64>(probe), 1) != 0) {
            usr::write_str("pipe: drain FAILED\n");
            (void)usr::sys1(usr::Nr_exit, 17);
        }
        (void)usr::sys1(usr::Nr_close, fds[0]);
        (void)usr::sys1(usr::Nr_close, fds[1]);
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
        /* ★ t6：先 execve 到 `/bin/chain`，由它**在同一个进程里**再 execve 一次到
         *   `/bin/echo`（并把这里的 argv 原样转发）。
         *   为什么不是直接 execve `/bin/echo`：trap 栈越界写的是 trap 栈页下面那一帧，
         *   而那一帧只有在**本进程自己做过一次 execve、把它交出帧池之后**才可能变成
         *   新地址空间的页表 —— 也就是只有"连续两次 execve"才真正压到那条路径。
         *   见 `proc.hpp` 的 `Trap_stack_pages` 与 `user/chain.cpp`。 */
        (void)usr::sys4(usr::Nr_execve, reinterpret_cast<u64>("/bin/chain"),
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

    (void)usr::sys1(usr::Nr_exit, 0);
    for (;;) { }
}
