/* ★ verifier t8 的**独立**探针 A：逐系统调用语义（**零/极少 fork**）。
 *
 * 为什么另写一份：`user/b3.cpp` 是 t6 自己写的验收程序 —— 它证明的是
 * "t6 的实现符合 t6 的理解"。复核需要一份**不由实现者编写**的判据：
 *   · 每条期望值在这里**单独推导**（POSIX / riscv64 Linux ABI / 主机上的
 *     `user/hello.txt` 字节数），不从 `b3.cpp` 抄；
 *   · 覆盖 t6 没写判据的地方（dup 的共享文件偏移、lseek 负偏移、fstat 的目录/
 *     字符设备格、ioctl 的 fd 校验、prlimit64 的 ESRCH、范围外的 ENOSYS 清单是
 *     **逐编号**验的）；
 *   · 复核 t7 提出的三条（`wait4` 忽略 pid/options、`openat` 忽略 flags、
 *     `rt_sigreturn` 的 SPP 净化）。
 *
 * 覆盖：getpid/getppid/getcwd/set_tid_address/dup/dup3/fcntl/lseek/fstat/ioctl/
 *       clock_gettime/readv/writev/uname/prlimit64/exit_group/wait4/rt_sigreturn/
 *       Deny 三态/范围外 28 编号。
 *
 * 用法（见 verify/v14/run.sh）：编译成 `/init` 塞进一份**变体 initramfs**，
 * 内核与对象文件跟被测构建**完全相同**，只换 `/init` 这一个条目。
 *
 * 输出：`V14V PASS|FAIL|INFO <名字> = <观测值>` / 结尾 `V14V DONE checks=N fails=M`
 */

#include "probe.hpp"

using namespace v14v;

namespace {

/* ---------------- 身份 / getcwd ---------------- */

void check_identity() noexcept
{
    const i64 pid = usr::sys0(usr::Nr_getpid);
    mark("getpid(/init)==1", pid == 1, pid);
    const i64 ppid = usr::sys0(usr::Nr_getppid);
    mark("getppid(/init)==0（init 没有父进程）", ppid == 0, ppid);
    const i64 tid = usr::sys1(usr::Nr_set_tid_address, 0);
    mark("set_tid_address()==getpid 且 !=0", tid == pid && tid != 0, tid);
}

void check_getcwd() noexcept
{
    char cwd[8] = {};
    cwd[3] = 'Z';                                       /* 哨兵：越界写会改掉它 */
    const i64 r = usr::sys2(usr::Nr_getcwd, reinterpret_cast<u64>(cwd), sizeof(cwd));
    /* Linux 语义：成功返回 **buf 指针**（不是 0），内容是 NUL 结尾的 cwd */
    mark("getcwd(8) 返回 buf 指针",
         r == static_cast<i64>(reinterpret_cast<u64>(cwd)), r);
    mark("getcwd 内容是 \"/\"", cwd[0] == '/' && cwd[1] == 0, 0);
    mark("getcwd 不越界写（NUL 之后不动）", cwd[2] == 0 && cwd[3] == 'Z', cwd[3]);

    const i64 r2 = usr::sys2(usr::Nr_getcwd, reinterpret_cast<u64>(cwd), 1);
    mark("getcwd(size=1)==-ERANGE", r2 == -34, r2);
    const i64 r3 = usr::sys2(usr::Nr_getcwd, 0, 8);
    mark("getcwd(buf=NULL)==-EINVAL", r3 == -22, r3);
    const i64 r4 = usr::sys2(usr::Nr_getcwd, Kernel_va, 8);
    mark("getcwd(内核地址)==-EFAULT", r4 == -14, r4);
}

/* ---------------- 文件 / stat / lseek ---------------- */

[[nodiscard]] i64 open_hello() noexcept
{
    return usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                     reinterpret_cast<u64>("/hello.txt"), 0, 0);
}

void check_file_and_stat() noexcept
{
    /* 独立推导的期望：`wc -c user/hello.txt` = 25；首 5 字节 = "hello"。 */
    const i64 fd = open_hello();
    mark("openat(/hello.txt)>=3", fd >= 3, fd);
    if (fd < 3) { return; }

    u8 st[128] = {};
    const i64 fs = usr::sys2(usr::Nr_fstat, static_cast<u64>(fd), reinterpret_cast<u64>(st));
    mark("fstat(file)==0", fs == 0, fs);
    mark("fstat.st_size==25", rd64(st + 48) == 25, static_cast<i64>(rd64(st + 48)));
    mark("fstat.st_mode 是普通文件",
         (rd32(st + 16) & 0o170000u) == 0o100000u, static_cast<i64>(rd32(st + 16)));
    mark("fstat.st_nlink>=1", rd32(st + 20) >= 1, static_cast<i64>(rd32(st + 20)));
    mark("fstat.st_dev!=0", rd64(st + 0) != 0, static_cast<i64>(rd64(st + 0)));
    mark("fstat.st_ino!=0", rd64(st + 8) != 0, static_cast<i64>(rd64(st + 8)));
    mark("fstat.st_blksize==4096", rd32(st + 56) == 4096, static_cast<i64>(rd32(st + 56)));

    char b[8] = {};
    const i64 r = usr::sys3(usr::Nr_read, static_cast<u64>(fd), reinterpret_cast<u64>(b), 5);
    mark("read(fd,5)==5", r == 5, r);
    mark("read 的内容是 \"hello\"", b[0] == 'h' && b[4] == 'o', 0);

    mark("lseek(SEEK_END)==25",
         usr::sys3(usr::Nr_lseek, static_cast<u64>(fd), 0, 2) == 25, 0);
    mark("lseek(SEEK_END,-25)==0",
         usr::sys3(usr::Nr_lseek, static_cast<u64>(fd), static_cast<u64>(-25), 2) == 0, 0);
    mark("lseek(SEEK_CUR,+2)==2",
         usr::sys3(usr::Nr_lseek, static_cast<u64>(fd), 2, 1) == 2, 0);
    char c[4] = {};
    const i64 r2 = usr::sys3(usr::Nr_read, static_cast<u64>(fd), reinterpret_cast<u64>(c), 2);
    mark("read 从新偏移读（SEEK_CUR 真的生效）", r2 == 2 && c[0] == 'l' && c[1] == 'l', r2);
    mark("lseek(负偏移)==-EINVAL",
         usr::sys3(usr::Nr_lseek, static_cast<u64>(fd), static_cast<u64>(-1), 0) == -22, 0);
    mark("lseek(whence=9)==-EINVAL",
         usr::sys3(usr::Nr_lseek, static_cast<u64>(fd), 0, 9) == -22, 0);
    mark("lseek(99)==-EBADF",
         usr::sys3(usr::Nr_lseek, 99, 0, 0) == -9, 0);

    mark("fstat(fd,NULL)==-EFAULT",
         usr::sys2(usr::Nr_fstat, static_cast<u64>(fd), 0) == -14, 0);
    mark("fstat(99)==-EBADF", usr::sys2(usr::Nr_fstat, 99, reinterpret_cast<u64>(st)) == -9, 0);

    u8 st2[128] = {};
    (void)usr::sys2(usr::Nr_fstat, 2, reinterpret_cast<u64>(st2));
    mark("fstat(2) 是字符设备",
         (rd32(st2 + 16) & 0o170000u) == 0o020000u, static_cast<i64>(rd32(st2 + 16)));

    const i64 dfd = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                              reinterpret_cast<u64>("/"), 0, 0);
    mark("openat(\"/\")>=3", dfd >= 3, dfd);
    if (dfd >= 3) {
        u8 st3[128] = {};
        (void)usr::sys2(usr::Nr_fstat, static_cast<u64>(dfd), reinterpret_cast<u64>(st3));
        mark("fstat(dir) 是目录",
             (rd32(st3 + 16) & 0o170000u) == 0o040000u, static_cast<i64>(rd32(st3 + 16)));
        char z[4] = {};
        mark("read(dir)==-EISDIR",
             usr::sys3(usr::Nr_read, static_cast<u64>(dfd), reinterpret_cast<u64>(z), 4) == -21, 0);
        mark("lseek(dir)==-ESPIPE",
             usr::sys3(usr::Nr_lseek, static_cast<u64>(dfd), 0, 0) == -29, 0);
        (void)usr::sys1(usr::Nr_close, static_cast<u64>(dfd));
    }

    /* 恶意指针（P0-6）：内核地址/未映射一律 EFAULT，但合法缓冲必须仍然成功 */
    char ok[8] = {};
    mark("read(fd, 内核地址)==-EFAULT",
         usr::sys3(usr::Nr_read, static_cast<u64>(fd), Kernel_va, 8) == -14, 0);
    mark("read(fd, 未映射用户地址)==-EFAULT",
         usr::sys3(usr::Nr_read, static_cast<u64>(fd), Unmapped_va, 8) == -14, 0);
    mark("read(fd, 合法缓冲)==4",
         usr::sys3(usr::Nr_read, static_cast<u64>(fd), reinterpret_cast<u64>(ok), 4) == 4, 0);
    mark("read(99)==-EBADF",
         usr::sys3(usr::Nr_read, 99, reinterpret_cast<u64>(ok), 4) == -9, 0);
    mark("write(只读文件 fd)==-EROFS",
         usr::sys3(usr::Nr_write, static_cast<u64>(fd),
                   reinterpret_cast<u64>("x"), 1) == -30, 0);

    mark("openat(不存在)==-ENOENT",
         usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                   reinterpret_cast<u64>("/no-such-file"), 0, 0) == -2, 0);
    mark("openat(path=NULL)==-EFAULT",
         usr::sys4(usr::Nr_openat, static_cast<u64>(-100), 0, 0, 0) == -14, 0);
    mark("openat(path=内核地址)==-EFAULT",
         usr::sys4(usr::Nr_openat, static_cast<u64>(-100), Kernel_va, 0, 0) == -14, 0);

    u8 st4[128] = {};
    const i64 nf = usr::sys4(usr::Nr_newfstatat, static_cast<u64>(-100),
                             reinterpret_cast<u64>("/hello.txt"),
                             reinterpret_cast<u64>(st4), 0);
    mark("newfstatat(/hello.txt)==0", nf == 0, nf);
    mark("newfstatat.st_size==25", rd64(st4 + 48) == 25, static_cast<i64>(rd64(st4 + 48)));

    (void)usr::sys1(usr::Nr_close, static_cast<u64>(fd));
}

/* ---------------- dup / fcntl ---------------- */

void check_dup_fcntl() noexcept
{
    const i64 fd = open_hello();
    if (fd < 3) { return; }

    const i64 d1 = usr::sys1(usr::Nr_dup, static_cast<u64>(fd));
    mark("dup(fd)>=3 且 != fd", d1 >= 3 && d1 != fd, d1);
    if (d1 < 3) { return; }

    mark("fcntl(F_GETFD)==0（初始无 CLOEXEC）",
         usr::sys3(usr::Nr_fcntl, static_cast<u64>(d1), 1, 0) == 0, 0);
    mark("fcntl(F_SETFD,FD_CLOEXEC)==0",
         usr::sys3(usr::Nr_fcntl, static_cast<u64>(d1), 2, 1) == 0, 0);
    mark("fcntl(F_GETFD)==FD_CLOEXEC",
         usr::sys3(usr::Nr_fcntl, static_cast<u64>(d1), 1, 0) == 1, 0);
    const i64 d2 = usr::sys1(usr::Nr_dup, static_cast<u64>(d1));
    mark("dup 清 CLOEXEC",
         d2 >= 3 && usr::sys3(usr::Nr_fcntl, static_cast<u64>(d2), 1, 0) == 0, d2);

    const i64 d3 = usr::sys3(usr::Nr_fcntl, static_cast<u64>(fd), 0, 10);
    mark("fcntl(F_DUPFD,10)>=10", d3 >= 10, d3);
    mark("fcntl(cmd=99)==-EINVAL",
         usr::sys3(usr::Nr_fcntl, static_cast<u64>(fd), 99, 0) == -22, 0);
    mark("fcntl(99,F_GETFD)==-EBADF",
         usr::sys3(usr::Nr_fcntl, 99, 1, 0) == -9, 0);

    /* ★ POSIX：dup 出来的是**同一个打开文件描述** ⇒ 偏移必须共享。
     *   t6 的 b3 没验这一条。 */
    (void)usr::sys3(usr::Nr_lseek, static_cast<u64>(fd), 0, 0);
    char a[8] = {};
    char b[8] = {};
    const i64 ra = usr::sys3(usr::Nr_read, static_cast<u64>(fd), reinterpret_cast<u64>(a), 3);
    const i64 rb = usr::sys3(usr::Nr_read, static_cast<u64>(d1), reinterpret_cast<u64>(b), 3);
    mark("dup 共享文件偏移（POSIX ⇒ 第二个 read 从偏移 3 起）",
         ra == 3 && rb == 3 && b[0] == 'l' && b[1] == 'o', rb);

    (void)usr::sys1(usr::Nr_close, static_cast<u64>(d1));
    if (d2 >= 3) { (void)usr::sys1(usr::Nr_close, static_cast<u64>(d2)); }
    if (d3 >= 3) { (void)usr::sys1(usr::Nr_close, static_cast<u64>(d3)); }
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(fd));
}

/* ---------------- dup3 / 重定向 ---------------- */

void check_dup3_redirect() noexcept
{
    u32 pfd[2] = { 0, 0 };
    const i64 p = usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(pfd), 0);
    mark("pipe2()==0", p == 0, p);
    if (p != 0) { return; }

    mark("dup3(old==new)==-EINVAL",
         usr::sys3(usr::Nr_dup3, static_cast<u64>(pfd[0]), static_cast<u64>(pfd[0]), 0) == -22, 0);
    mark("dup3(坏 flags)==-EINVAL",
         usr::sys3(usr::Nr_dup3, static_cast<u64>(pfd[0]), 4, 0x1000) == -22, 0);
    mark("dup3(99)==-EBADF",
         usr::sys3(usr::Nr_dup3, 99, 4, 0) == -9, 0);

    const i64 d = usr::sys3(usr::Nr_dup3, static_cast<u64>(pfd[1]), 1, 0);
    mark("dup3(pipe_w,1)==1（0/1/2 可被覆盖）", d == 1, d);
    if (d == 1) {
        const char msg[] = "V14V-redirect-7";       /* ★ 15 字节（我第一版把它数成 17 了） */
        const i64 w = usr::sys3(usr::Nr_write, 1, reinterpret_cast<u64>(msg), sizeof(msg) - 1);
        mark("写 fd1 进了管道（15 字节）", w == 15, w);
        char back[24] = {};
        const i64 rr = usr::sys3(usr::Nr_read, static_cast<u64>(pfd[0]),
                                 reinterpret_cast<u64>(back), 23);
        mark("从管道读回 15 字节", rr == 15, rr);
        mark("管道内容一致（首 V / 尾 7）", back[0] == 'V' && back[14] == '7', 0);
        mark("close(1)==0（0/1/2 也是合法 fd）", usr::sys1(usr::Nr_close, 1) == 0, 0);
    }
    es("V14V: fd1 已 close ⇒ 下面这行进控制台（回落语义）\n");

    const i64 e = usr::sys3(usr::Nr_dup3, static_cast<u64>(pfd[0]), 5, 0x8'0000ull);
    mark("dup3(...,O_CLOEXEC)==5", e == 5, e);
    mark("dup3 记下了 CLOEXEC",
         e == 5 && usr::sys3(usr::Nr_fcntl, 5, 1, 0) == 1, 0);

    (void)usr::sys1(usr::Nr_close, static_cast<u64>(pfd[0]));
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(pfd[1]));
    if (e == 5) { (void)usr::sys1(usr::Nr_close, 5); }
}

/* ---------------- ioctl ---------------- */

void check_ioctl() noexcept
{
    u8 t[64] = {};
    const i64 r1 = usr::sys3(usr::Nr_ioctl, 2, 0x5401 /*TCGETS*/, reinterpret_cast<u64>(t));
    mark("ioctl(fd2,TCGETS)==0", r1 == 0, r1);
    mark("TCGETS 的 c_lflag==0x800B(ICANON|ECHO|ISIG|IEXTEN)", rd32(t + 12) == 0x800B,
         static_cast<i64>(rd32(t + 12)));

    u8 ws[8] = {};
    const i64 r2 = usr::sys3(usr::Nr_ioctl, 2, 0x5413 /*TIOCGWINSZ*/, reinterpret_cast<u64>(ws));
    mark("ioctl(TIOCGWINSZ)==0", r2 == 0, r2);
    mark("TIOCGWINSZ = 24x80", ws[0] == 24 && ws[2] == 80, ws[0]);

    mark("ioctl(未知 req)==-ENOTTY",
         usr::sys3(usr::Nr_ioctl, 2, 0x1234, reinterpret_cast<u64>(t)) == -25, 0);
    mark("ioctl(99,TCGETS)==-EBADF",
         usr::sys3(usr::Nr_ioctl, 99, 0x5401, reinterpret_cast<u64>(t)) == -9, 0);
    mark("ioctl(fd2,TCGETS,NULL)==-EFAULT",
         usr::sys3(usr::Nr_ioctl, 2, 0x5401, 0) == -14, 0);
    mark("ioctl(fd2,TCSETS,用户缓冲)==0（v1 接受）",
         usr::sys3(usr::Nr_ioctl, 2, 0x5402, reinterpret_cast<u64>(t)) == 0, 0);
}

/* ---------------- readv / writev ---------------- */

struct Iovec { u64 base; u64 len; };

void check_vectors() noexcept
{
    const i64 fd = open_hello();
    if (fd < 3) { return; }

    char p[3] = {};
    char q[4] = {};
    char s[5] = {};
    Iovec v[3] = { { reinterpret_cast<u64>(p), 2 },
                   { reinterpret_cast<u64>(q), 3 },
                   { reinterpret_cast<u64>(s), 4 } };
    const i64 r = usr::sys3(usr::Nr_readv, static_cast<u64>(fd), reinterpret_cast<u64>(v), 3);
    mark("readv 三段累计 9", r == 9, r);
    mark("readv 逐段填对（p=\"he\",q=\"llo\",s=\" fro\"）",
         p[0] == 'h' && p[1] == 'e' && q[0] == 'l' && q[2] == 'o' &&
         s[0] == ' ' && s[3] == 'o', 0);
    mark("readv(iovcnt=0)==0",
         usr::sys3(usr::Nr_readv, static_cast<u64>(fd), reinterpret_cast<u64>(v), 0) == 0, 0);
    mark("readv(iovcnt=9)==-EINVAL",
         usr::sys3(usr::Nr_readv, static_cast<u64>(fd), reinterpret_cast<u64>(v), 9) == -22, 0);

    char w1[6] = { 'V', '1', '4', 'V', '-', 'w' };
    char w2[6] = { 'v', '-', 't', 'w', 'o', '\n' };
    Iovec wv[2] = { { reinterpret_cast<u64>(w1), 6 }, { reinterpret_cast<u64>(w2), 6 } };
    const i64 w = usr::sys3(usr::Nr_writev, 2, reinterpret_cast<u64>(wv), 2);
    mark("writev 两段累计 12", w == 12, w);
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(fd));
}

/* ---------------- clock_gettime / uname / prlimit64 ---------------- */

void check_time_uname_limits() noexcept
{
    u8 t1[16] = {};
    u8 t2[16] = {};
    const i64 c1 = usr::sys2(usr::Nr_clock_gettime, 1, reinterpret_cast<u64>(t1));
    const i64 c2 = usr::sys2(usr::Nr_clock_gettime, 1, reinterpret_cast<u64>(t2));
    mark("clock_gettime(MONOTONIC)==0", c1 == 0 && c2 == 0, c1);
    mark("clock_gettime 的 nsec<1e9", rd64(t1 + 8) < 1000000000ull,
         static_cast<i64>(rd64(t1 + 8)));
    const u64 a = rd64(t1) * 1000000000ull + rd64(t1 + 8);
    const u64 b = rd64(t2) * 1000000000ull + rd64(t2 + 8);
    mark("clock_gettime 单调不减", b >= a, static_cast<i64>(b - a));
    mark("clock_gettime(REALTIME)==0",
         usr::sys2(usr::Nr_clock_gettime, 0, reinterpret_cast<u64>(t1)) == 0, 0);
    mark("clock_gettime(BOOTTIME=7)==0",
         usr::sys2(usr::Nr_clock_gettime, 7, reinterpret_cast<u64>(t1)) == 0, 0);
    mark("clock_gettime(clk=99)==-EINVAL",
         usr::sys2(usr::Nr_clock_gettime, 99, reinterpret_cast<u64>(t1)) == -22, 0);
    mark("clock_gettime(NULL)==-EFAULT",
         usr::sys2(usr::Nr_clock_gettime, 1, 0) == -14, 0);
    info("clock_gettime(PROCESS_CPUTIME_ID=2)（文档只承诺 0/1/4/7）",
         usr::sys2(usr::Nr_clock_gettime, 2, reinterpret_cast<u64>(t1)));

    char u[390] = {};
    const i64 un = usr::sys1(usr::Nr_uname, reinterpret_cast<u64>(u));
    mark("uname()==0", un == 0, un);
    char sysname[7] = {};
    char machine[8] = {};
    for (unsigned i = 0; i < 6; ++i) { sysname[i] = u[i]; }
    for (unsigned i = 0; i < 7; ++i) { machine[i] = u[4 * 65 + i]; }
    mark("uname.sysname==\"Linux\"", streq(sysname, "Linux"), 0);
    mark("uname.machine==\"riscv64\"", streq(machine, "riscv64"), 0);
    mark("uname.nodename 非空", u[65] != 0, u[65]);
    mark("uname.release 非空", u[130] != 0, u[130]);
    mark("uname 无越界写（第 6 段之后仍是 0）", u[389] == 0, u[389]);
    mark("uname(NULL)==-EFAULT", usr::sys1(usr::Nr_uname, 0) == -14, 0);

    u8 rl[16] = {};
    const i64 p1 = usr::sys4(usr::Nr_prlimit64, 0, 7 /*NOFILE*/, 0, reinterpret_cast<u64>(rl));
    mark("prlimit64(NOFILE)==0", p1 == 0, p1);
    mark("prlimit64.NOFILE cur==max==32", rd64(rl) == 32 && rd64(rl + 8) == 32,
         static_cast<i64>(rd64(rl)));
    u8 rl2[16] = {};
    (void)usr::sys4(usr::Nr_prlimit64, 0, 3 /*STACK*/, 0, reinterpret_cast<u64>(rl2));
    mark("prlimit64.STACK == 64 页 * 4096 = 262144", rd64(rl2) == 64 * 4096,
         static_cast<i64>(rd64(rl2)));
    u8 rl3[16] = {};
    (void)usr::sys4(usr::Nr_prlimit64, 0, 4 /*CORE*/, 0, reinterpret_cast<u64>(rl3));
    mark("prlimit64.CORE == 0", rd64(rl3) == 0, static_cast<i64>(rd64(rl3)));
    mark("prlimit64(new!=0)==-EPERM",
         usr::sys4(usr::Nr_prlimit64, 0, 7, 1, reinterpret_cast<u64>(rl)) == -1, 0);
    mark("prlimit64(pid=9999)==-ESRCH",
         usr::sys4(usr::Nr_prlimit64, 9999, 7, 0, reinterpret_cast<u64>(rl)) == -3, 0);
    mark("prlimit64(old=NULL)==-EFAULT",
         usr::sys4(usr::Nr_prlimit64, 0, 7, 0, 0) == -14, 0);
}

/* ---------------- 范围外的 ENOSYS 清单（逐编号） ---------------- */

void check_out_of_scope_enosys() noexcept
{
    struct Probe { u64 nr; const char* name; };
    const Probe list[] = {
        {  33, "mknodat" },      {  34, "mkdirat" },     {  35, "unlinkat" },
        {  36, "symlinkat" },    {  37, "linkat" },      {  39, "umount2" },
        {  40, "mount" },        {  43, "statfs" },      {  45, "truncate" },
        {  46, "ftruncate" },    {  48, "faccessat" },   {  49, "chdir" },
        {  50, "fchdir" },       {  73, "ppoll" },       {  78, "readlinkat" },
        {  98, "futex" },        { 101, "nanosleep" },   { 116, "syslog" },
        { 123, "sched_getaffinity" }, { 130, "tkill" },  { 131, "tgkill" },
        { 153, "times" },        { 163, "getrlimit" },   { 164, "setrlimit" },
        { 167, "prctl" },        { 179, "sysinfo" },     { 226, "mprotect" },
        { 276, "renameat2" },
    };
    int bad = 0;
    for (unsigned i = 0; i < sizeof(list) / sizeof(list[0]); ++i) {
        const i64 r = usr::sys0(list[i].nr);
        if (r != -38) {
            ++bad;
            es("V14V FAIL 范围外应 ENOSYS: ");
            es(list[i].name);
            es(" = ");
            en(r);
            es("\n");
            ++g_total;
            ++g_fails;
        }
    }
    mark("范围外 28 个编号全部 ==-ENOSYS", bad == 0, bad);
}

/* ---------------- Deny 三态 / 未知编号 ---------------- */

void check_deny_and_unknown() noexcept
{
    mark("setuid(146)==-EPERM（不是 -ENOSYS）", usr::sys1(146, 0) == -1, 0);
    mark("umask(166)==-EPERM", usr::sys1(166, 0o022) == -1, 0);
    mark("getuid(174)==-ENOSYS（合成视图待裁决）", usr::sys0(174) == -38, 0);
    mark("getgid(176)==-ENOSYS", usr::sys0(176) == -38, 0);
    mark("未知编号 9999==-ENOSYS", usr::sys0(9999) == -38, 0);
    mark("未知编号 1234==-ENOSYS", usr::sys0(1234) == -38, 0);
}

/* ---------------- exit_group（1 次 fork） ---------------- */

void check_exit_group() noexcept
{
    const i64 kid = usr::sys0(usr::Nr_clone);
    if (kid == 0) {
        (void)usr::sys1(usr::Nr_exit_group, 42);
        for (;;) { }
    }
    u64 st = 0;
    (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid), reinterpret_cast<u64>(&st), 0, 0);
    mark("exit_group(42) 穿过 wait4", ((st >> 8) & 0xFF) == 42,
         static_cast<i64>((st >> 8) & 0xFF));
}

/* ---------------- t7 观察 ①：wait4 是否用 a0(pid) / a2(options) ----------------
 *
 * 两条独立的判别：
 *   (a) 有一个**已死的**子进程时，`wait4(9999, ..., 0)` 正确语义是 `-ECHILD`
 *       （没有 pid==9999 的子进程）。若返回那个子进程的 pid ⇒ **a0 被忽略**。
 *   (b) 有一个**还活着的**子进程时，`wait4(child, ..., WNOHANG)` 正确语义是**立刻返回 0**。
 *       若返回 child 的 pid ⇒ **WNOHANG 被忽略**（被当成阻塞等待）。
 * 两条都只用**返回值**判别，不依赖计时。为了不把探针挂死，(b) 里的孙子进程
 * 用**有界**的 yield 次数（真被当成阻塞等待时它也会在有限步内退出）。 */

void check_wait4_semantics() noexcept
{
    /* ---- (a) a0(pid) 是否被使用 ---- */
    const i64 z = usr::sys0(usr::Nr_clone);
    if (z == 0) {
        (void)usr::sys1(usr::Nr_exit, 5);
        for (;;) { }
    }
    for (int i = 0; i < 4; ++i) { (void)usr::sys0(usr::Nr_sched_yield); }   /* 让它变成僵尸 */
    u64 st = 0;
    const i64 r = usr::sys4(usr::Nr_wait4, 9999, reinterpret_cast<u64>(&st), 0, 0);
    info("wait4(pid=9999) 的返回（正确应是 -ECHILD=-10）", r);
    mark("wait4(9999) 不认领别人的子进程（a0 被使用）", r == -10, r);
    if (r > 0) {
        /* 它把 pid=9999 当成了"任意子进程" ⇒ 把真正的僵尸收掉，保持后面干净 */
        (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(r), reinterpret_cast<u64>(&st), 0, 0);
    } else {
        (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(z), reinterpret_cast<u64>(&st), 0, 0);
    }

    /* ---- (b) WNOHANG 是否被使用 ---- */
    const i64 c = usr::sys0(usr::Nr_clone);
    if (c == 0) {
        const i64 g = usr::sys0(usr::Nr_clone);
        if (g == 0) {
            for (int i = 0; i < 300; ++i) { (void)usr::sys0(usr::Nr_sched_yield); }
            (void)usr::sys1(usr::Nr_exit, 7);
            for (;;) { }
        }
        u64 st2 = 0;
        const i64 r0 = usr::sys4(usr::Nr_wait4, static_cast<u64>(g),
                                 reinterpret_cast<u64>(&st2), 1 /*WNOHANG*/, 0);
        es("V14V INFO wait4(WNOHANG) 子进程里 r0="); en(r0);
        es("（g="); en(g); es("）\n");
        /* 编码给父进程：0=WNOHANG 生效；1=忽略（返回了 pid）；2=负数；3=其它 */
        i64 code = 3;
        if (r0 == 0) { code = 0; }
        else if (r0 == g) { code = 1; }
        else if (r0 < 0) { code = 2; }
        (void)usr::sys1(usr::Nr_exit, static_cast<u64>(code));
        for (;;) { }
    }
    u64 stc = 0;
    (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(c), reinterpret_cast<u64>(&stc), 0, 0);
    const i64 got = static_cast<i64>((stc >> 8) & 0xFF);
    info("wait4(WNOHANG) 的编码（0=生效 / 1=被忽略）", got);
    mark("wait4(WNOHANG) 立刻回 0（options 被使用）", got == 0, got);
}

/* ---------------- t7 观察 ②：openat 是否用 a2(flags) ----------------
 *
 * 只读 fs 上，对**已存在**文件用 `O_WRONLY` open 的正确语义是 `-EROFS`（或至少
 * 打开后的写必须失败）。这里把两件事分开记：
 *   · 打开是否成功（若成功 ⇒ flags 被忽略）；
 *   · 打开成功后 write 是否 `-EROFS`（若如此，则那个 fd 是"成功的只读 fd"）。 */

void check_openat_flags() noexcept
{
    const i64 w = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                            reinterpret_cast<u64>("/hello.txt"), 1 /*O_WRONLY*/, 0);
    info("openat(/hello.txt, O_WRONLY) 的返回", w);
    if (w >= 3) {
        const i64 wr = usr::sys3(usr::Nr_write, static_cast<u64>(w),
                                 reinterpret_cast<u64>("x"), 1);
        info("O_WRONLY 打开的 fd 上 write 的返回（-30=-EROFS）", wr);
        mark("O_WRONLY 打开已存在文件后**写不会成功**（不假成功）", wr < 0, wr);
        (void)usr::sys1(usr::Nr_close, static_cast<u64>(w));
    }

    const i64 t = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                            reinterpret_cast<u64>("/hello.txt"),
                            0x200 /*O_TRUNC*/ | 1 /*O_WRONLY*/, 0);
    info("openat(/hello.txt, O_WRONLY|O_TRUNC) 的返回", t);
    if (t >= 3) { (void)usr::sys1(usr::Nr_close, static_cast<u64>(t)); }

    const i64 c = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                            reinterpret_cast<u64>("/v14v-new"), 0101 /*O_WRONLY|O_CREAT*/,
                            0o644);
    info("openat(/v14v-new, O_WRONLY|O_CREAT) 的返回", c);
    mark("O_CREAT 不假成功（回错误码）", c < 0, c);
    if (c >= 3) { (void)usr::sys1(usr::Nr_close, static_cast<u64>(c)); }
}

/* ---------------- 写路径诚实性 → 已挪到探针 D ----------------
 * 原因：`sh -c 'echo hi > /x'` 在**实测中让内核 panic**（见 docs/v1/t8-raw/verify_a.log 的
 * 第一轮），会把本文件后面的 exit_group/wait4/rt_sigreturn 判据一起带走。
 * 复核工具本身不该掩盖这个观测 —— 所以把它单独放一个探针（探针 D），
 * 让"它真的把内核打死"这件事在日志里清清楚楚。 */

/* ---------------- 写路径诚实性（与探针 A 第 1 次运行的位置**完全一致**） ---------------- */

void check_write_path_honesty() noexcept
{
    const i64 rc = run_sh("echo hi > /v14v-out || exit 5");
    mark("sh 的 \"> file\" 真失败（P0-4 未做的直接证据）", rc == 5, rc);
}

/* ---------------- t7 的安全项：rt_sigreturn 是否净化 sstatus.SPP ----------------
 *
 * 攻击面（不需要信号）：`rt_sigreturn` 的上下文由**用户栈**给出，
 * 所以用户可以直接摆一份 `sstatus.SPP=1` 的上下文，让 `sret` 落到 **S 模式**。
 *   · 修好了 ⇒ 内核清洗 SPP ⇒ 回到 U 模式执行 `sepc`（= 我的续跑点）；
 *   · 没修 ⇒ `sret` 在 S 模式取指一个 U=1 的页 ⇒ S 模式异常 ⇒ 内核 panic（日志可见）。
 * 为了让父进程能继续报结论，这一段放在**子进程**里做。
 * 期望：子进程以 0 退出（续跑点跑到了）；若看到 PANIC / 子进程被信号杀死 ⇒ 未净化。 */

alignas(16) u64 g_sigctx[68] = { 1 };

extern "C" void v14v_after_sigreturn() noexcept
{
    es("V14V INFO rt_sigreturn 续跑点：回到了 U 模式，exit(0)\n");
    (void)usr::sys1(usr::Nr_exit, 0);
    for (;;) { }
}

extern "C" void __attribute__((noinline)) v14v_try_spp1() noexcept
{
    u64 sp_here = 0;
    asm volatile("mv %0, sp" : "=r"(sp_here));
    for (unsigned i = 0; i < 68; ++i) { g_sigctx[i] = 0; }
    g_sigctx[2]  = sp_here;                                                /* 恢复后的 sp */
    g_sigctx[32] = reinterpret_cast<u64>(&v14v_after_sigreturn);           /* sepc @256 */
    /* sstatus @264：SPP=1（攻击目标）+ SPIE=1 + FS=Dirty(3) */
    g_sigctx[33] = (1ull << 8) | (1ull << 5) | (3ull << 13);
    asm volatile(
        "mv   t0, %0\n"
        "mv   sp, t0\n"
        "li   a7, 139\n"
        "ecall\n"
        :
        : "r"(reinterpret_cast<u64>(&g_sigctx[0]))
        : "t0", "a7", "memory");
    for (;;) { }
}

void check_rt_sigreturn_spp() noexcept
{
    const i64 kid = usr::sys0(usr::Nr_clone);
    if (kid == 0) {
        es("V14V INFO rt_sigreturn 子进程：交给内核一份 sstatus.SPP=1 的上下文\n");
        v14v_try_spp1();
        es("V14V INFO rt_sigreturn 子进程：rt_sigreturn 回来了（异常路径）\n");
        (void)usr::sys1(usr::Nr_exit, 99);
        for (;;) { }
    }
    u64 st = 0;
    (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid), reinterpret_cast<u64>(&st), 0, 0);
    const i64 code = static_cast<i64>((st >> 8) & 0xFF);
    info("rt_sigreturn(SPP=1) 子进程的 wait 状态（低 7 位=信号号则被信号杀）",
         static_cast<i64>(st & 0x7F));
    mark("rt_sigreturn 净化 SPP：子进程回到 U 模式并以 0 退出（没进 S 模式）",
         code == 0 && (st & 0x7F) == 0, code);
}

} // namespace


/* ---------------- ★ t10 的二分装置（F2）----------------
 *
 * 与 `v14_verify_orig.cpp` 的**唯一区别**：每跑完一个前置检查，就在子进程里跑一次
 * `busybox sh -c 'echo hi > /v14v-out || exit 5'`，并打印**原始 wait 状态**。
 * 第一个让 busybox 死在信号下的阶段就是触发条件 —— 一次 QEMU 定位，不再 log2(N)。
 * 找到触发点后立刻停（`g_done`），避免后面的阶段重复污染。 */

namespace {

int g_done = -1;      /* 非零 ⇒ 已定位，停止后续阶段 */

void bisect_probe(const char* stage) noexcept
{
    if (g_done != 0) { return; }
    es("V14B stage=");
    es(stage);
    es(" ");

    static char b0[] = "sh";
    static char b1[] = "-c";
    static char b2[] = "echo hi > /v14v-out || exit 5";
    static char* av[4] = { b0, b1, b2, nullptr };
    static char bb[] = "busybox";
    av[0] = bb;

    const i64 kid = usr::sys0(usr::Nr_clone);
    if (kid < 0) { es("clone FAILED="); en(kid); es("\n"); return; }
    if (kid == 0) {
        (void)usr::sys4(usr::Nr_execve, reinterpret_cast<u64>("/bin/busybox"),
                        reinterpret_cast<u64>(av), 0, 0);
        (void)usr::sys1(usr::Nr_exit_group, 253);
        for (;;) { }
    }
    u64 st = 0;
    (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid), reinterpret_cast<u64>(&st), 0, 0);
    es("status="); en(static_cast<i64>(st));
    es(" exit=");  en(static_cast<i64>((st >> 8) & 0xFF));
    es(" sig=");   en(static_cast<i64>(st & 0x7F));
    es("\n");

    if ((st & 0x7F) != 0) {
        g_done = 1;
        es("V14B FIRST_TRIGGER = ");
        es(stage);
        es(" （busybox 死在信号 ");
        en(static_cast<i64>(st & 0x7F));
        es(" 下）\n");
    }
}

} // namespace

extern "C" void _start(long argc, char** argv) noexcept
{
    (void)argc;
    (void)argv;
    begin("探针 BISECT：定位 busybox 重定向触发 a_crash 的前置步骤（F2）");
    g_done = 0;
    check_identity();
    bisect_probe("check_identity");
    check_getcwd();
    bisect_probe("check_getcwd");
    check_file_and_stat();
    bisect_probe("check_file_and_stat");
    check_dup_fcntl();
    bisect_probe("check_dup_fcntl");
    check_dup3_redirect();
    bisect_probe("check_dup3_redirect");
    check_ioctl();
    bisect_probe("check_ioctl");
    check_vectors();
    bisect_probe("check_vectors");
    check_time_uname_limits();
    bisect_probe("check_time_uname_limits");
    check_out_of_scope_enosys();
    bisect_probe("check_out_of_scope_enosys");
    check_deny_and_unknown();
    bisect_probe("check_deny_and_unknown");
    check_openat_flags();
    bisect_probe("check_openat_flags");
    check_write_path_honesty();
    bisect_probe("check_write_path_honesty");
    check_exit_group();
    bisect_probe("check_exit_group");
    check_wait4_semantics();
    bisect_probe("check_wait4_semantics");
    check_rt_sigreturn_spp();
    bisect_probe("check_rt_sigreturn_spp");

    if (g_done == 0) { es("V14B NO_TRIGGER：全部阶段都没能让 busybox 死在信号下\n"); }
    const int rc = finish();
    (void)usr::sys1(usr::Nr_exit, static_cast<u64>(rc));
    for (;;) { }
}
