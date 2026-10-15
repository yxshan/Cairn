/* ★ V14/B3-1 的**独立验收程序**：逐个系统调用验语义，不依赖"代码里写了 case"。
 *
 * 为什么必须有它：busybox 的报告只能说明"某个编号被调到过"，说明不了"语义对不对"。
 * 这里对每个编号都给出**可判别的判据**（返回值、errno、以及数据是否真的流动），
 * 失败时打印 `b3: FAIL <名字>` 并以非零码退出 ⇒ `make test` 的门禁会炸。
 *
 * 覆盖：getpid/getppid/getcwd/set_tid_address/dup/dup3/fcntl/lseek/fstat/ioctl/
 *       clock_gettime/readv/writev/uname/prlimit64/exit_group（子进程）+ Deny 表。
 *
 * ⚠️ 用户程序**不能有 `.bss`**（`user.ld` 的 ASSERT）：所有缓冲都在栈上或显式初始化。 */

#include "sys.hpp"

namespace {

/* ★ 报告一律走 **stderr（fd 2）**：本程序有一段要把 fd 1 重定向进管道
 *   （验 `dup3` + "fd 1 是真表项"），若判据也写 fd 1，那几行会跟着进管道 ——
 *   实测现象是"日志在这里整段消失"，很难与"挂住"区分。 */
void es(const char* s) noexcept
{
    u64 n = 0;
    while (s[n] != 0) { ++n; }
    (void)usr::sys3(usr::Nr_write, 2, reinterpret_cast<u64>(s), n);
}

void en(u64 v) noexcept
{
    char buf[24] = {};
    unsigned k = 0;
    if (v == 0) { buf[k++] = '0'; }
    char tmp[24] = {};
    unsigned t = 0;
    while (v > 0) { tmp[t++] = static_cast<char>('0' + v % 10); v /= 10; }
    while (t > 0) { buf[k++] = tmp[--t]; }
    (void)usr::sys3(usr::Nr_write, 2, reinterpret_cast<u64>(buf), k);
}

/* ⚠️ 初值**故意非零**：`int g_fail = 0;` 是零初始化 ⇒ 落 `.bss`，而用户程序不能有
 * `.bss`（`user.ld` 的 ASSERT；装载器只按 PT_LOAD 的 memsz 清零，链接脚本要求
 * SIZEOF(.bss)==0 好让"没有隐藏依赖"这条可判别）。`_start` 一进来就把它复位成 0。 */
int g_fail = -1;

void report(const char* what, bool ok, i64 got) noexcept
{
    es("b3: ");
    es(what);
    es(" = ");
    en(static_cast<u64>(got));
    es(ok ? "  OK\n" : "  FAIL\n");
    if (!ok) { ++g_fail; }
}

[[nodiscard]] u32 rd32(const u8* p) noexcept
{
    return static_cast<u32>(p[0]) | (static_cast<u32>(p[1]) << 8) |
           (static_cast<u32>(p[2]) << 16) | (static_cast<u32>(p[3]) << 24);
}
[[nodiscard]] u64 rd64(const u8* p) noexcept
{
    u64 v = 0;
    for (int i = 7; i >= 0; --i) { v = (v << 8) | p[i]; }
    return v;
}

struct Iovec { u64 base; u64 len; };

} // namespace

extern "C" void _start(long argc, char** argv) noexcept
{
    (void)argc; (void)argv;
    g_fail = 0;
    es("b3: syscall 语义验收开始\n");

    /* ---- ① getpid / getppid ---- */
    const i64 pid  = usr::sys0(usr::Nr_getpid);
    const i64 ppid = usr::sys0(usr::Nr_getppid);
    report("getpid > 0", pid > 0, pid);
    report("getppid > 0", ppid > 0, ppid);

    /* ---- ② set_tid_address：**必须返回 tid（不是 0）** ---- */
    const i64 tid = usr::sys1(usr::Nr_set_tid_address, 0);
    report("set_tid_address == getpid", tid == pid, tid);

    /* ---- ③ getcwd ---- */
    char cwd[8] = {};
    const i64 gc = usr::sys2(usr::Nr_getcwd, reinterpret_cast<u64>(cwd), sizeof(cwd));
    report("getcwd -> \"/\"", gc > 0 && cwd[0] == '/' && cwd[1] == 0, gc);

    /* ---- ④ ioctl：白名单内成功、白名单外 -ENOTTY（三态可判别） ---- */
    u8 term[64] = {};
    const i64 io1 = usr::sys3(usr::Nr_ioctl, 1, usr::TCGETS, reinterpret_cast<u64>(term));
    report("ioctl(fd1,TCGETS) == 0", io1 == 0, io1);
    const i64 io2 = usr::sys3(usr::Nr_ioctl, 1, 0xDEAD'BEEFull, 0);
    report("ioctl(未知) == -ENOTTY", io2 == -25, io2);

    /* ---- ⑤ clock_gettime ---- */
    u8 ts[16] = {};
    const i64 cg = usr::sys2(usr::Nr_clock_gettime, 1 /*MONOTONIC*/, reinterpret_cast<u64>(ts));
    report("clock_gettime == 0", cg == 0, cg);
    report("clock_gettime 纳秒 < 1e9", rd64(ts + 8) < 1000000000ull,
           static_cast<i64>(rd64(ts + 8)));

    /* ---- ⑥ uname（合成视图） ---- */
    char uts[390] = {};
    const i64 un = usr::sys1(usr::Nr_uname, reinterpret_cast<u64>(uts));
    report("uname == 0", un == 0, un);
    report("uname.sysname == \"Linux\"", uts[0] == 'L' && uts[1] == 'i' && uts[2] == 'n', 0);
    report("uname.machine == \"riscv64\"",
           uts[4 * 65 + 0] == 'r' && uts[4 * 65 + 1] == 'i' && uts[4 * 65 + 6] == '4', 0);

    /* ---- ⑦ prlimit64：只读查询 ---- */
    u8 rl[16] = {};
    const i64 pl = usr::sys4(usr::Nr_prlimit64, 0, 7 /*NOFILE*/, 0, reinterpret_cast<u64>(rl));
    report("prlimit64(NOFILE) == 0", pl == 0, pl);
    report("prlimit64.cur == Max_fds(32)", rd64(rl) == 32, static_cast<i64>(rd64(rl)));
    const i64 pl2 = usr::sys4(usr::Nr_prlimit64, 0, 3, 1, 0);
    report("prlimit64(new != 0) == -EPERM", pl2 == -1, pl2);

    /* ---- ⑧ Deny 表 → -EPERM（不是 ENOSYS） ---- */
    const i64 su = usr::sys1(usr::Nr_setuid, 0);
    report("setuid(0) == -EPERM", su == -1, su);
    const i64 um = usr::sys1(usr::Nr_umask, 0o022);
    report("umask(022) == -EPERM", um == -1, um);

    /* ---- ⑨ 未知编号 → -ENOSYS（这条**必须**保持，libc 的降级路径依赖它） ---- */
    const i64 eno = usr::sys0(9999);
    report("未知编号 == -ENOSYS", eno == -38, eno);

    /* ---- ⑩ 文件：open/fstat/lseek/fcntl/readv ---- */
    const i64 fd = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                             reinterpret_cast<u64>("/hello.txt"), 0, 0);
    report("openat(/hello.txt) >= 3", fd >= 3, fd);

    u8 st[128] = {};
    const i64 fs = usr::sys2(usr::Nr_fstat, static_cast<u64>(fd), reinterpret_cast<u64>(st));
    report("fstat == 0", fs == 0, fs);
    report("fstat.st_size == 25", rd64(st + 48) == 25, static_cast<i64>(rd64(st + 48)));
    report("fstat.st_mode 是普通文件", (rd32(st + 16) & 0o170000u) == 0o100000u, 0);

    const i64 se = usr::sys3(usr::Nr_lseek, static_cast<u64>(fd), 0, 2 /*SEEK_END*/);
    report("lseek(SEEK_END) == 25", se == 25, se);
    const i64 sc = usr::sys3(usr::Nr_lseek, static_cast<u64>(fd), 0, 1 /*SEEK_CUR*/);
    report("lseek(SEEK_CUR) == 25", sc == 25, sc);
    const i64 ss = usr::sys3(usr::Nr_lseek, static_cast<u64>(fd), 6, 0 /*SEEK_SET*/);
    report("lseek(SEEK_SET,6) == 6", ss == 6, ss);

    const i64 gf = usr::sys3(usr::Nr_fcntl, static_cast<u64>(fd), 1 /*F_GETFD*/, 0);
    report("fcntl(F_GETFD) == 0", gf == 0, gf);

    /* readv：两个 iovec 从偏移 6 读到结尾 => "from the initramfs\n" 共 19 字节 */
    char v1[7] = {};
    char v2[16] = {};
    Iovec iovs[2] = { { reinterpret_cast<u64>(v1), 6 }, { reinterpret_cast<u64>(v2), 16 } };
    const i64 rv = usr::sys3(usr::Nr_readv, static_cast<u64>(fd), reinterpret_cast<u64>(iovs), 2);
    report("readv 累计 19", rv == 19, rv);
    report("readv 第 1 段是 \"from t\"", v1[0] == 'f' && v1[1] == 'r' && v1[5] == 't', 0);

    /* ---- ⑪ dup / dup3：**fd 1 成为真表项**（重定向的基础） ---- */
    const i64 d1 = usr::sys1(usr::Nr_dup, static_cast<u64>(fd));
    report("dup >= 3", d1 >= 3, d1);
    report("dup 是**不同**的 fd", d1 != fd, d1);

    u32 pfd[2] = { 0, 0 };
    const i64 p2 = usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(pfd), 0);
    report("pipe2 == 0", p2 == 0, p2);
    const i64 d3 = usr::sys3(usr::Nr_dup3, static_cast<u64>(pfd[1]), 1, 0);
    /* 现在 fd 1 是管道的写端 ⇒ 写 1 必须**进管道**，而不是上控制台。 */
    const char msg[] = "redirected-to-pipe";
    const i64 w1 = (d3 == 1)
        ? usr::sys3(usr::Nr_write, 1, reinterpret_cast<u64>(msg), sizeof(msg) - 1) : -99;
    char rbuf[32] = {};
    const i64 rr = (d3 == 1)
        ? usr::sys3(usr::Nr_read, static_cast<u64>(pfd[0]), reinterpret_cast<u64>(rbuf), 31) : -99;
    const i64 cl1 = usr::sys1(usr::Nr_close, 1);   // 关掉 fd1 ⇒ 回到控制台（判据也在这一条上）
    report("dup3(pipe_w, 1) == 1", d3 == 1, d3);
    report("close(1) == 0（0/1/2 也是合法 fd）", cl1 == 0, cl1);
    report("write(fd1) 走了管道", w1 == static_cast<i64>(sizeof(msg) - 1), w1);
    report("从管道读回同样字节数", rr == static_cast<i64>(sizeof(msg) - 1), rr);
    report("管道内容与写入一致", rbuf[0] == 'r' && rbuf[9] == 'd', 0);

    /* writev：两段一起写回控制台（这里 fd1 已恢复成控制台） */
    char wv1[6] = { 'w', 'r', 'i', 't', 'e', 'v' };
    char wv2[8] = { '-', 't', 'w', 'o', '\n', 0, 0, 0 };
    Iovec wio[2] = { { reinterpret_cast<u64>(wv1), 6 }, { reinterpret_cast<u64>(wv2), 5 } };
    const i64 wv = usr::sys3(usr::Nr_writev, 1, reinterpret_cast<u64>(wio), 2);
    report("writev 累计 11", wv == 11, wv);

    const i64 c1 = usr::sys1(usr::Nr_close, static_cast<u64>(d1));
    const i64 c2 = usr::sys1(usr::Nr_close, static_cast<u64>(fd));
    const i64 c3 = usr::sys1(usr::Nr_close, static_cast<u64>(pfd[0]));
    const i64 c4 = usr::sys1(usr::Nr_close, static_cast<u64>(pfd[1]));
    report("四个 fd 全部 close 成功", c1 == 0 && c2 == 0 && c3 == 0 && c4 == 0,
           c1 + c2 + c3 + c4);

    /* ---- ⑫ exit_group：在**子进程**里走一次（单线程 ⇒ 与 exit 同义） ---- */
    const i64 kid = usr::sys0(usr::Nr_clone);
    if (kid == 0) {
        es("b3: child -> exit_group(42)\n");
        (void)usr::sys1(usr::Nr_exit_group, 42);
        for (;;) { }
    }
    es("b3: clone returned kid="); en(static_cast<u64>(kid)); es("\n");
    u64 status = 0;
    (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid), reinterpret_cast<u64>(&status), 0, 0);
    report("exit_group(42) 穿过 wait4", ((status >> 8) & 0xFF) == 42, static_cast<i64>((status >> 8) & 0xFF));

    es(g_fail == 0 ? "b3: 全部系统调用语义判据通过\n"
                               : "b3: 有判据失败\n");
    (void)usr::sys1(usr::Nr_exit, g_fail == 0 ? 0 : 1);
    for (;;) { }
}
