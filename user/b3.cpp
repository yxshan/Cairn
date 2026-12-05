/** @brief V14/B3-1 的独立验收程序（@see docs/v1/子代理-v14-B3-任务单.md）：逐个系统调用验语义。
 * @resp    对每个编号给出可判别的判据（返回值、errno、以及数据是否真的流动），覆盖
 *          getpid/getppid/getcwd/set_tid_address/dup/dup3/fcntl/lseek/fstat/ioctl/clock_gettime/
 *          readv/writev/uname/prlimit64/exit_group（子进程）+ Deny 表 + 重定向 + 2>&1（编号源见 @see docs/abi/riscv64-syscalls.tsv）。
 * @nonresp 不回答"某个编号有没有被调到过"（那是 busybox 的 ENOSYS 报告做的事）：它只回答"语义对不对"。
 * @onfail  失败时打 `b3: FAIL <名字>`（实际输出形如 `b3: <判据名> = <实测值>  FAIL`），最后以非零码退出。
 * @note    为什么必须有它：busybox 的报告只能说明"某个编号被调到过"，说明不了"语义对不对"；
 *          两者互为交叉证据（busybox 说谁被调到，本程序说语义对不对）。
 * @warning 用户程序不能有 `.bss`（`user.ld` 的 ASSERT）：所有缓冲都在栈上或显式初始化，
 *          静态数组一律用非零初值（例如 `{ ' ' }`）以便落到 `.data`。
 * @see     docs/v1/子代理-v14-实现说明.md */
#include "sys.hpp"

/* 能力掩码的打包格式（见 include/kernel/syscall/syscall.hpp）：
 * 低 16 位 = 专属权利，次 8 位 = 通用位（Duplicate / Transfer）。
 * 通用位的语义是"把这个能力转交/复制给别人"，不是"能不能用它做事" ——
 * 所以操作用例要【只收窄权利、保留通用位】，否则测的是通用位而不是权利。 */
constexpr u64 kRightsMask  = 0x0000FFFFull;
constexpr u64 kGenericMask = 0x00FF0000ull;


namespace {

// 报告一律走 stderr（fd 2）：本程序有一段要把 fd 1 重定向进管道（验 dup3 与"fd 1 是真表项"），
// 若判据也写 fd 1，那几行会跟着进管道 —— 实测现象是"日志在这里整段消失"，很难与"挂住"区分。
// 所以 es/en 的 fd 写死为 2；这也顺带让管道里收到的字节能单独判（对照那几条 2>&1 判据）。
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
// 失败计数（最终也当退出码），初值故意非零。
// 为什么必须非零：`int g_fail = 0;` 是零初始化，因此会落 `.bss`，而用户程序不能有 `.bss`
// （`user.ld` 的 ASSERT：装载器只按 PT_LOAD 的 memsz 清零，链接脚本要求 SIZEOF(.bss)==0，
// 好让"没有隐藏依赖"这条可判别）。代价是初值会被当成"已有失败"，所以 `_start` 一进来就把它复位成 0。
int g_fail = -1;
// @brief 打印一条判据（`b3: <名字> = <实测值>  OK/FAIL`）；@post 失败时 `g_fail` 加一，退出码由它决定。
void report(const char* what, bool ok, i64 got) noexcept
{
    es("b3: ");
    es(what);
    es(" = ");
    en(static_cast<u64>(got));
    es(ok ? "  OK\n" : "  FAIL\n");
    if (!ok) { ++g_fail; }
}
// @brief 从字节流里读小端的 u32 / u64（直接调 syscall 时没有 libc 的 helper）。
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
// Iovec：`readv`/`writev` 的散列表项（base/len 各 8 字节，与内核收到的布局一致）。
struct Iovec { u64 base; u64 len; };
// Msghdr：`sendmsg`/`recvmsg` 的头（56 字节，与 init.cpp 的 fdpass 一致）。
struct Msghdr {
    u64 name; u32 namelen; u32 pad0;
    u64 iov; u64 iovlen;
    u64 control; u64 controllen;
    u32 flags; u32 pad1;
};
static_assert(sizeof(Msghdr) == 56, "msghdr 必须 56 字节");

// @brief 跑 `busybox sh -c <脚本>`，把它的 stdout 收进 `buf`；@return 读到的字节数（0 = 管道里没有东西）。
// @pre   `cap` 要留出结尾 NUL 的位置（函数内部会写 `buf[n] = 0`）。
// 为什么要捕获：fd 1 与 fd 2 都是控制台，`2>&1` 成功与失败在串口上长得一样；
// 只有把 sh 的 stdout 换成管道，才能用"管道里有没有字节"来判别。
// @note  管道的 read 在本内核是"空就回 0"而不是阻塞，所以这里用 WNOHANG 轮询 + 让出重试。
[[nodiscard]] u64 capture_sh(const char* script, char* buf, u64 cap) noexcept
{
    u32 pfd[2] = { 0, 0 };
    if (usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(pfd), 0) != 0) { return 0; }
    const i64 kid = usr::sys0(usr::Nr_clone);
    if (kid < 0) { return 0; }
    if (kid == 0) {
        (void)usr::sys1(usr::Nr_close, static_cast<u64>(pfd[0]));
        (void)usr::sys3(usr::Nr_dup3, static_cast<u64>(pfd[1]), 1, 0);   // stdout 进管道
        (void)usr::sys1(usr::Nr_close, static_cast<u64>(pfd[1]));
        static char b0[] = "busybox";
        static char b1[] = "sh";
        static char b2[] = "-c";
        static char sc[200] = { ' ' };          // 非零初值（用户程序不能有 .bss）
        unsigned k = 0;
        while (script[k] != 0 && k < sizeof(sc) - 1) { sc[k] = script[k]; ++k; }
        sc[k] = 0;
        static char* av[5] = { b0, b1, b2, sc, nullptr };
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
                                reinterpret_cast<u64>(&ws), 1 /*WNOHANG*/, 0);
        if (w == kid) { break; }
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
// 为什么不用 `busybox sh -c '…'` 来跑 applet：busybox 的 `sh` 把 `rm`/`sleep` 当外部命令，
// 按 PATH 找 `/bin/rm` —— 而我们的 initramfs 里只有 `/bin/busybox`（没有 applet 的别名条目，
// 也没有符号链接），于是只会得到 `sh: rm: not found`（exit 127）。
// 直接按 applet 名分派才是"真的跑到那个 applet"，也是 t8 探针用的形式（@see docs/v1/子代理-t8-独立验证.md）。
// @brief 跑 `busybox <a1> [a2] [a3]`；@return 退出码；负值 = 被信号杀死（-信号号）。
// @pre   三个参数按序截到 63 字节；参数放静态缓冲（用户程序不能有 .bss，静态数组一律非零初值）。
// @warning 退出码本身不可全信：范围外的 applet 可能"假成功"（F6 有留档，@see docs/v1/子代理-t10-修复说明.md）。
[[nodiscard]] i64 run_busybox_applet(const char* a1, const char* a2, const char* a3) noexcept
{
    const i64 kid = usr::sys0(usr::Nr_clone);
    if (kid < 0) { return -1; }
    if (kid == 0) {
        static char b0[] = "busybox";
        static char buf[4][64] = { { ' ' }, { ' ' }, { ' ' }, { ' ' } };  // 非零初值，落到 .data（不能有 .bss）
        const char* src[3] = { a1, a2, a3 };
        static char* av[5] = { b0, nullptr, nullptr, nullptr, nullptr };
        unsigned n = 1;
        for (unsigned i = 0; i < 3; ++i) {
            if (src[i] == 0) { break; }
            unsigned k = 0;
            while (src[i][k] != 0 && k < 63) { buf[i][k] = src[i][k]; ++k; }
            buf[i][k] = 0;
            av[n++] = buf[i];
        }
        (void)usr::sys4(usr::Nr_execve, reinterpret_cast<u64>("/bin/busybox"),
                        reinterpret_cast<u64>(av), 0, 0);
        (void)usr::sys1(usr::Nr_exit_group, 253);
        for (;;) { }
    }
    u64 st = 0;
    (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid), reinterpret_cast<u64>(&st), 0, 0);
    if ((st & 0x7F) != 0) { return -static_cast<i64>(st & 0x7F); }
    return static_cast<i64>((st >> 8) & 0xFF);
}

} // namespace
// @brief 入口：按编号逐个跑判据，全部通过才以 0 退出（失败计数在 `g_fail` 里，非 0 即失败）。
/* 句柄权利衰减的判据（参见 ADR-0024）：句柄的权利可以被【单调】收窄，而且收窄之后真的生效。
 * 每条都走 report()，所以任何一条失败都会让 b3 的汇总行变化、退出码非 0。 */
static void check_cap_rights() noexcept
{
    //  这里必须开一个【真正可写】的 fd：收窄的意义是"本来能写、收窄之后不能写"。
    // 若开只读文件，按 ADR-0026 的授予规则它本来就没有 Write，"收窄后写不了"就成了一条空判据（参见 ADR-0026）。
    // 归档条目开不了 O_RDWR（-EROFS），所以在覆盖层新建一个。
    const i64 fd = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                             reinterpret_cast<u64>("/v14v-cap"),
                             0x40 | 2 /*O_CREAT|O_RDWR*/, 0o644);
    report("cap: openat 得到可写 fd", fd >= 3, fd);
    if (fd < 3) { return; }
    //  正对照：收窄【之前】必须能写。没有这一条，"收窄后写不了"可能只是因为它本来就不能写。
    const i64 w0 = usr::sys3(usr::Nr_write, static_cast<u64>(fd),
                             reinterpret_cast<u64>("x"), 1);
    report("cap: 收窄前 write == 1", w0 == 1, w0);

    // 读回当前掩码：不假定位的含义，只用"它自己"构造一个必然合法的子集。
    const i64 m0 = usr::sys1(usr::Nr_cap_rights_get, static_cast<u64>(fd));
    report("cap: get 返回非负掩码", m0 >= 0, m0);

    // 只留最低位权利（File::Read），通用位原样保留 —— 见 kRightsMask 的说明。
    const u64 narrowed = (static_cast<u64>(m0) & kGenericMask) | (static_cast<u64>(m0) & kRightsMask & 1u);
    const i64 r1 = usr::sys2(usr::Nr_cap_rights_limit, static_cast<u64>(fd), narrowed);
    report("cap: 收窄到子集 = 0", r1 == 0, r1);

    const i64 w = usr::sys3(usr::Nr_write, static_cast<u64>(fd),
                            reinterpret_cast<u64>("x"), 1);
    report("cap: 收窄后 write = -EBADF(-9)", w == -9, w);          // 精确到具体 errno，不只看符号

    // 放大必须失败，而且【不改状态】—— 这是 ADR-0024 的核心不变式（参见 ADR-0024）。
    const i64 r2 = usr::sys2(usr::Nr_cap_rights_limit, static_cast<u64>(fd),
                             static_cast<u64>(m0) | 0xFFFFu);
    report("cap: 尝试放大 = -EPERM", r2 == -1, r2);
    const i64 m2 = usr::sys1(usr::Nr_cap_rights_get, static_cast<u64>(fd));
    report("cap: 放大失败后掩码未变", m2 == static_cast<i64>(narrowed), m2);

    // dup 继承【当时】的权利；控制台没有能力对象，两条都要 -EPERM。
    const i64 dfd = usr::sys1(usr::Nr_dup, static_cast<u64>(fd));
    const i64 m3 = dfd >= 3 ? usr::sys1(usr::Nr_cap_rights_get, static_cast<u64>(dfd)) : -1;
    report("cap: dup 继承收窄后的掩码", m3 == static_cast<i64>(narrowed), m3);
    const i64 c = usr::sys1(usr::Nr_cap_rights_get, 1);
    report("cap: stdout 仅持 CharDevice Write", c == 2, c);

    if (dfd >= 3) { (void)usr::sys1(usr::Nr_close, static_cast<u64>(dfd)); }
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(fd));
}

/*  openat 的授予必须按请求的访问模式收窄（参见 ADR-0026）。
 * 三种模式各验一条负、一条正：只读后写必拒、只写后读必拒、读写两者皆成。
 * 最后的"读写皆成"是正对照 —— 没有它，一个"把所有 fd 都收成只读"的实现也能通过。 */
static void check_open_access_mode() noexcept
{
    // ① O_RDONLY：写必须拒，读必须成。
    const i64 ro = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                             reinterpret_cast<u64>("/hello.txt"), 0, 0);
    report("mode: O_RDONLY 打开得到 fd", ro >= 3, ro);
    if (ro >= 3) {
        const i64 w = usr::sys3(usr::Nr_write, static_cast<u64>(ro),
                                reinterpret_cast<u64>("x"), 1);
        report("mode: O_RDONLY 后 write = -EBADF(-9)", w == -9, w);
        char b[2] = {};
        const i64 r = usr::sys3(usr::Nr_read, static_cast<u64>(ro),
                                reinterpret_cast<u64>(b), 1);
        report("mode: O_RDONLY 后 read == 1", r == 1, r);
        (void)usr::sys1(usr::Nr_close, static_cast<u64>(ro));
    }

    // ② O_WRONLY：读必须拒，写必须成。
    const i64 wo = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                             reinterpret_cast<u64>("/v14v-wonly"),
                             0x40 | 1 /*O_CREAT|O_WRONLY*/, 0o644);
    report("mode: O_WRONLY 打开得到 fd", wo >= 3, wo);
    if (wo >= 3) {
        const i64 w = usr::sys3(usr::Nr_write, static_cast<u64>(wo),
                                reinterpret_cast<u64>("y"), 1);
        report("mode: O_WRONLY 后 write == 1", w == 1, w);
        char b[2] = {};
        const i64 r = usr::sys3(usr::Nr_read, static_cast<u64>(wo),
                                reinterpret_cast<u64>(b), 1);
        report("mode: O_WRONLY 后 read = -EBADF(-9)", r == -9, r);
        (void)usr::sys1(usr::Nr_close, static_cast<u64>(wo));
    }

    // ③ O_RDWR（正对照）：读写都要成。
    const i64 rw = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                             reinterpret_cast<u64>("/v14v-rdwr"),
                             0x40 | 2 /*O_CREAT|O_RDWR*/, 0o644);
    report("mode: O_RDWR 打开得到 fd", rw >= 3, rw);
    if (rw >= 3) {
        const i64 w = usr::sys3(usr::Nr_write, static_cast<u64>(rw),
                                reinterpret_cast<u64>("z"), 1);
        report("mode: O_RDWR 后 write == 1", w == 1, w);
        const i64 sk = usr::sys3(usr::Nr_lseek, static_cast<u64>(rw), 0, 0);
        report("mode: O_RDWR 后 lseek 0 == 0", sk == 0, sk);
        char b[2] = {};
        const i64 r = usr::sys3(usr::Nr_read, static_cast<u64>(rw),
                                reinterpret_cast<u64>(b), 1);
        report("mode: O_RDWR 后 read == 1", r == 1, r);
        (void)usr::sys1(usr::Nr_close, static_cast<u64>(rw));
    }

    // ④ O_TRUNC 是写意图：在没有 Dir::Write 的目录里必须拒，而且要拒在
    //    "存储只读"那道边界之前（次序见 ADR-0026；/bin 是派生目录，没有 Write）（参见 ADR-0026）。
    const i64 tr = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                             reinterpret_cast<u64>("/bin/echo"), 0x200 /*O_TRUNC*/, 0);
    //  深度不再冒充权威之后，权利这关过了，回答的是存储那道边界（参见 ADR-0027）。
    report("mode: 归档里的 O_TRUNC = -EROFS(-30)", tr == -30, tr);
}

/* 管道端（Channel 能力）也要能被收窄 —— 只测文件不够。
 * 这一段同时钉死一个测量陷阱：`pipe2` 写的是 u32[2]，若用 i64[2] 接，
 * 读到的就是 fd_r | (fd_w << 32)，那个数当然在 fd 表里查不到。 */
static void check_cap_rights_channel() noexcept
{
    u32 p32[2] = { 0, 0 };
    const i64 p2 = usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(p32), 0);
    report("pipe2 == 0", p2 == 0, p2);
    if (p2 != 0) { return; }
    // 原始 fd 号：判据里的"fd 是多少"必须用真实数字，不能推断。
    es("b3: INFO 管道整流 u32 读法：fd_r = "); en(static_cast<u64>(p32[0]));
    es("  fd_w = "); en(static_cast<u64>(p32[1])); es("\n");
    // 同一块内存按 i64 读一次 —— 这就是上一版探针用的读法。
    const u64 as_i64 = *reinterpret_cast<u64*>(p32);
    es("b3: INFO 同一块内存按 i64 读 = "); en(as_i64); es("\n");
    report("cap: u32[0] 是合法 fd (< Max_fds)", p32[0] < 32, static_cast<i64>(p32[0]));

    const i64 m = usr::sys1(usr::Nr_cap_rights_get, static_cast<u64>(p32[0]));
    report("cap: 管道端 get 非负", m >= 0, m);
    // 同上：权利只留最低位，通用位保留。
    const u64 narrowed = (static_cast<u64>(m) & kGenericMask) | (static_cast<u64>(m) & kRightsMask & 1u);
    const i64 r = usr::sys2(usr::Nr_cap_rights_limit, static_cast<u64>(p32[0]), narrowed);
    report("cap: 管道端收窄 = 0", r == 0, r);
    const i64 r2 = usr::sys2(usr::Nr_cap_rights_limit, static_cast<u64>(p32[0]),
                             static_cast<u64>(m) | 0xFFFFu);
    report("cap: 管道端放大 = -EPERM", r2 == -1, r2);
    const i64 m2 = usr::sys1(usr::Nr_cap_rights_get, static_cast<u64>(p32[0]));
    report("cap: 管道端掩码未变", m2 == static_cast<i64>(narrowed), m2);
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(p32[0]));
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(p32[1]));
}

/* 目录 fd 也要能被收窄 —— Dir 是路径遍历的授权依据（参见 ADR-0014），
 * 收窄目录才是"把它交给不可信代码、而它只能看我允许的那一层"的落点。
 * 旗标 0x10000 = O_DIRECTORY，取值见 src/syscall/syscall.cpp 的 kO_DIRECTORY。 */
static void check_cap_rights_dir() noexcept
{
    const i64 fd = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                             reinterpret_cast<u64>("/"), 0x10000, 0);
    report("cap: 打开目录得到 fd", fd >= 3, fd);
    if (fd < 3) { return; }

    const i64 m = usr::sys1(usr::Nr_cap_rights_get, static_cast<u64>(fd));
    report("cap: 目录 fd get 非负", m >= 0, m);

    // 同上：权利只留最低位，通用位保留。
    const u64 narrowed = (static_cast<u64>(m) & kGenericMask) | (static_cast<u64>(m) & kRightsMask & 1u);
    const i64 r = usr::sys2(usr::Nr_cap_rights_limit, static_cast<u64>(fd), narrowed);
    report("cap: 目录收窄 = 0", r == 0, r);

    const i64 r2 = usr::sys2(usr::Nr_cap_rights_limit, static_cast<u64>(fd),
                             static_cast<u64>(m) | 0xFFFFu);
    report("cap: 目录放大 = -EPERM", r2 == -1, r2);

    const i64 m2 = usr::sys1(usr::Nr_cap_rights_get, static_cast<u64>(fd));
    report("cap: 目录掩码未变", m2 == static_cast<i64>(narrowed), m2);

    (void)usr::sys1(usr::Nr_close, static_cast<u64>(fd));
}

/* 只读能力必须真的能读 —— 这是一条【正】对照。
 * 反例只有在"用只读能力读成功"时才暴露：现有判据只测"收窄到 0 之后必须失败"，
 * 那条把 Read 检查写成 Write 也照样过（变异矩阵实测：无判据变红）。
 * （参见 ADR-0024 与 docs/v1/交接-V14进度.md 的变异矩阵一节） */
static void check_readonly_read() noexcept
{
    const i64 fd = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                             reinterpret_cast<u64>("/hello.txt"), 0, 0);
    report("roread: openat(/hello.txt, O_RDONLY) 得到 fd", fd >= 3, fd);
    if (fd < 3) { return; }

    char b[8] = { 0 };
    const i64 n = usr::sys3(usr::Nr_read, static_cast<u64>(fd),
                            reinterpret_cast<u64>(b), 1);
    report("roread: 只读能力能读到 1 字节", n == 1, n);
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(fd));

    // 负对照：另开一个 fd，只留 Seek（把 Read 收走），read 必须精确回 -9。
    const i64 fd2 = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                              reinterpret_cast<u64>("/hello.txt"), 0, 0);
    if (fd2 < 3) { report("roread: 第二个 fd", false, fd2); return; }
    const i64 m2 = usr::sys1(usr::Nr_cap_rights_get, static_cast<u64>(fd2));
    const u64 keep_generic2 = static_cast<u64>(m2) & kGenericMask;
    const i64 r2 = usr::sys2(usr::Nr_cap_rights_limit, static_cast<u64>(fd2),
                             keep_generic2 | 0x02u);          // 只留 Seek
    report("roread: 只留 Seek = 0", r2 == 0, r2);
    const i64 n2 = usr::sys3(usr::Nr_read, static_cast<u64>(fd2),
                             reinterpret_cast<u64>(b), 1);
    report("roread: 只留 Seek 时 read = -EBADF(-9)", n2 == -9, n2);
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(fd2));

    // 【真】只读能力的路径：父目录是派生出来的（只有 Lookup|Read）时，
    // openat 授予的是 File_read_only。根目录下打开反而拿到 read_write
    // （can_write 只看父目录的 Dir::Write，不看请求的访问模式）。
    const i64 fd3 = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                              reinterpret_cast<u64>("/bin/echo"), 0, 0);
    report("roread: 子目录里的文件 openat 得到 fd", fd3 >= 3, fd3);
    if (fd3 >= 3) {
        const i64 n3 = usr::sys3(usr::Nr_read, static_cast<u64>(fd3),
                                 reinterpret_cast<u64>(b), 1);
        report("roread: 派生目录下的只读能力能读到 1 字节", n3 == 1, n3);
        (void)usr::sys1(usr::Nr_close, static_cast<u64>(fd3));
    }
}

/* 收窄到【0 权利】之后，每一个 fd 操作都必须失败 —— 否则收窄就是可以被绕过的。
 * read 是对照：它已被证明会查（收窄到只剩 Read 时 write 回 -EACCES）。 */
static void check_cap_enforcement() noexcept
{
    const i64 fd = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                             reinterpret_cast<u64>("/hello.txt"), 0, 0);
    if (fd < 3) { report("enforce: openat 得到 fd", false, fd); return; }
    // 正对照：还没收窄时，lseek 与 fstat 必须【成功】。
    // 只证明"收窄后失败"是不够的 —— 那把 lseek 整个弄坏也能过。
    char pre[128] = { 0 };
    const i64 sk0 = usr::sys3(usr::Nr_lseek, static_cast<u64>(fd), 0, 0);
    report("enforce: 未收窄时 lseek >= 0", sk0 >= 0, sk0);
    const i64 fs0 = usr::sys2(usr::Nr_fstat, static_cast<u64>(fd), reinterpret_cast<u64>(pre));
    report("enforce: 未收窄时 fstat = 0", fs0 == 0, fs0);

    // 收窄到【0 项权利】，通用位原样保留（先读回当前掩码，否则 narrow 会因为
    // 请求的通用位超出授予而拒绝）。这样失败只可能来自权利，不会来自通用位。
    const i64 em = usr::sys1(usr::Nr_cap_rights_get, static_cast<u64>(fd));
    const i64 r = usr::sys2(usr::Nr_cap_rights_limit, static_cast<u64>(fd),
                            static_cast<u64>(em) & kGenericMask);
    if (r != 0) { report("enforce: 收窄到 0 = 0", false, r); (void)usr::sys1(usr::Nr_close, static_cast<u64>(fd)); return; }
    report("enforce: 收窄到 0 = 0", true, r);

    char buf[128] = { 0 };
    const i64 rd = usr::sys3(usr::Nr_read, static_cast<u64>(fd),
                             reinterpret_cast<u64>(buf), 1);
    report("enforce: 0 权利后 read = -EBADF(-9)", rd == -9, rd);      // 精确值：改坏了必须红（参见批次 10 的缺口）
    const i64 sk = usr::sys3(usr::Nr_lseek, static_cast<u64>(fd), 0, 0);
    report("enforce: 0 权利后 lseek = -EACCES(-13)", sk == -13, sk);  // Seek 权利已被收走
    const i64 fs = usr::sys2(usr::Nr_fstat, static_cast<u64>(fd),
                             reinterpret_cast<u64>(buf));
    report("enforce: 0 权利后 fstat = -EACCES(-13)", fs == -13, fs);  // GetAttr 权利已被收走
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(fd));
}

/* recvmsg 必须和 sendmsg 一样受权利约束（复核发现的不对称）。
 * 只做负对照：0 权利必须失败。正对照要构造真实 msghdr + iovec，
 * 而那些字段偏移只能靠读内核的 rd_le64 调用确认 —— 不猜，留待下一轮。 */
static void check_recvmsg_rights() noexcept
{
    u32 p32[2] = { 0, 0 };
    if (usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(p32), 0) != 0) {
        report("recv: pipe2 成功", false, -1);
        return;
    }
    // 同上：先读回当前掩码，只清权利、保留通用位。
    const i64 em2 = usr::sys1(usr::Nr_cap_rights_get, static_cast<u64>(p32[0]));
    const i64 r = usr::sys2(usr::Nr_cap_rights_limit, static_cast<u64>(p32[0]),
                            static_cast<u64>(em2) & kGenericMask);
    report("recv: 读端收窄到 0 = 0", r == 0, r);
    u8 mh[56] = { 0 };
    const i64 rv = usr::sys3(usr::Nr_recvmsg, static_cast<u64>(p32[0]),
                             reinterpret_cast<u64>(mh), 0);
    report("recv: 0 权利后 recvmsg = -EBADF", rv == -9, rv);   // 必须 -9：-11 是"没数据"，不是"权利被拒"
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(p32[0]));
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(p32[1]));
}

/* SCM_RIGHTS 的 Transfer 闸门（参见 ADR-0025）：把能力交给其他主体需要 Transfer。
 * 三格：带 Transfer 能发 / 收窄掉 Transfer 必须回 -EPERM / 被拒之后源 fd 仍然可用。
 * socketpair 的写端负责发；被发送的能力是管道读端（Channel 的默认通用位含 Transfer）。 */
/* 一格：发 msg_len 字节的消息，用 room 字节的接收缓冲收回来，检查返回值与尾部哨兵。
 * 哨兵是缓冲之后铺的 4 个 0x5A：越界写会把它改掉。 */
struct Iov_case { i64 got; bool guard_ok; };

[[nodiscard]] static Iov_case ipc_iov_case(const u32* sv, u64 msg_len, u64 room) noexcept
{
    char payload[16];
    for (u64 i = 0; i < 16; ++i) { payload[i] = static_cast<char>(0x41 + i); }
    Iovec iov{ reinterpret_cast<u64>(payload), msg_len };
    Msghdr sh{};
    sh.iov = reinterpret_cast<u64>(&iov);
    sh.iovlen = 1;
    (void)usr::sys3(usr::Nr_sendmsg, sv[0], reinterpret_cast<u64>(&sh), 0);

    u8 buf[24];
    for (u64 i = 0; i < sizeof(buf); ++i) { buf[i] = 0x5A; }
    Iovec riov{ reinterpret_cast<u64>(buf), room };
    Msghdr rh{};
    rh.iov = reinterpret_cast<u64>(&riov);
    rh.iovlen = 1;
    const i64 got = usr::sys3(usr::Nr_recvmsg, sv[1], reinterpret_cast<u64>(&rh), 0);
    bool guard = true;
    for (u64 i = room; i < sizeof(buf); ++i) { guard = guard && buf[i] == 0x5A; }
    return Iov_case{ got, guard };
}

/* `recvmsg` 必须遵守接收向量的长度：只写 min(消息长度, 那段向量的长度)，
 * 返回值是实际写入量。四格：0 / 1 / 8 / 16 字节缓冲，每格都查尾部哨兵未被改写。
 * （参见 docs/v1/代码审计-待修复问题-2026-12-04.md 第 2 条） */
static void check_recvmsg_iov_len() noexcept
{
    u32 sv[2] = { 0, 0 };
    if (usr::sys4(usr::Nr_socketpair, 1, 0, 0, reinterpret_cast<u64>(sv)) != 0) {
        report("iov: socketpair 成功", false, -1);
        return;
    }
    const Iov_case a = ipc_iov_case(sv, 16, 0);
    report("iov: 0 字节缓冲收 16 字节消息 = 0", a.got == 0, a.got);
    report("iov: 0 字节缓冲时哨兵未动", a.guard_ok, a.guard_ok ? 0 : -1);

    const Iov_case b = ipc_iov_case(sv, 16, 1);
    report("iov: 1 字节缓冲收 16 字节消息 = 1", b.got == 1, b.got);
    report("iov: 1 字节缓冲时尾部哨兵未动", b.guard_ok, b.guard_ok ? 0 : -1);

    const Iov_case c = ipc_iov_case(sv, 16, 8);
    report("iov: 8 字节缓冲收 16 字节消息 = 8", c.got == 8, c.got);
    report("iov: 8 字节缓冲时尾部哨兵未动", c.guard_ok, c.guard_ok ? 0 : -1);

    const Iov_case d = ipc_iov_case(sv, 16, 16);
    report("iov: 16 字节缓冲收满 = 16", d.got == 16, d.got);

    (void)usr::sys1(usr::Nr_close, static_cast<u64>(sv[0]));
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(sv[1]));
}

/* 一格：发 len 字节、再收一次，把两边的返回值原样带出来（用于报告实测值）。 */
struct Ipc_round { i64 sent; i64 got; };

[[nodiscard]] static Ipc_round ipc_round(const u32* sv, const char* p, u64 len) noexcept
{
    Iovec iov{ reinterpret_cast<u64>(p), len };
    Msghdr sh{};
    sh.iov = reinterpret_cast<u64>(&iov);
    sh.iovlen = 1;
    const i64 sent = usr::sys3(usr::Nr_sendmsg, sv[0], reinterpret_cast<u64>(&sh), 0);
    char out[16] = { 0 };
    Iovec riov{ reinterpret_cast<u64>(out), sizeof(out) };
    Msghdr rh{};
    rh.iov = reinterpret_cast<u64>(&riov);
    rh.iovlen = 1;
    const i64 got = usr::sys3(usr::Nr_recvmsg, sv[1], reinterpret_cast<u64>(&rh), 0);
    return Ipc_round{ sent, got };
}

/* `sendmsg`/`recvmsg` 成功时返回【传输的字节数】，不是消息内容。
 * 三格载荷：1 字节、8 个零字节、首字节为 0x80 的 16 字节 —— 后两格正好覆盖
 * 「内容为 0 时返回 0」与「首字节高位为 1 时被当成负错误码」这两个旧缺陷。
 * （参见 docs/v1/代码审计-待修复问题-2026-12-04.md 第 7 条） */
static void check_ipc_byte_count() noexcept
{
    u32 sv[2] = { 0, 0 };
    if (usr::sys4(usr::Nr_socketpair, 1, 0, 0, reinterpret_cast<u64>(sv)) != 0) {
        report("ipc: socketpair 成功", false, -1);
        return;
    }
    const char one[1] = { 'A' };
    const Ipc_round a = ipc_round(sv, one, 1);
    report("ipc: 发 1 字节返回 1", a.sent == 1, a.sent);
    report("ipc: 收 1 字节返回 1", a.got == 1, a.got);

    const char zeros[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
    const Ipc_round b = ipc_round(sv, zeros, 8);
    report("ipc: 发 8 个零字节返回 8", b.sent == 8, b.sent);
    report("ipc: 收 8 个零字节返回 8", b.got == 8, b.got);

    const char high[16] = { static_cast<char>(0x80), 0, 0, 0, 0, 0, 0, 0,
                            0, 0, 0, 0, 0, 0, 0, 0 };
    const Ipc_round c = ipc_round(sv, high, 16);
    report("ipc: 首字节高位为 1 时发 16 字节返回 16", c.sent == 16, c.sent);
    report("ipc: 首字节高位为 1 时收 16 字节返回 16", c.got == 16, c.got);

    (void)usr::sys1(usr::Nr_close, static_cast<u64>(sv[0]));
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(sv[1]));
}

static void check_scm_rights_transfer() noexcept
{
    u32 sv[2] = { 0, 0 };
    if (usr::sys4(usr::Nr_socketpair, 1, 0, 0, reinterpret_cast<u64>(sv)) != 0) {
        report("scm: socketpair 成功", false, -1);
        return;
    }
    u32 pay[2] = { 0, 0 };
    if (usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(pay), 0) != 0) {
        report("scm: pipe2 成功", false, -1);
        return;
    }

    u8 ctl[24] = { 0 };
    u64* const p0 = reinterpret_cast<u64*>(ctl);
    u32* const p1 = reinterpret_cast<u32*>(ctl);
    p0[0] = 20;                       // cmsg_len
    p1[2] = 1;                        // SOL_SOCKET
    p1[3] = 1;                        // SCM_RIGHTS
    p1[4] = pay[0];                   // 要交出去的那个 fd
    char payload[4] = { 'o', 'k', 0, 0 };
    Iovec iov{ reinterpret_cast<u64>(payload), 2 };
    Msghdr mh{};
    mh.iov = reinterpret_cast<u64>(&iov);
    mh.iovlen = 1;
    mh.control = reinterpret_cast<u64>(ctl);
    mh.controllen = sizeof(ctl);

    // 正对照：管道读端带 Transfer，应当发得出去。
    const i64 ok = usr::sys3(usr::Nr_sendmsg, static_cast<u64>(sv[1]),
                             reinterpret_cast<u64>(&mh), 0);
    report("scm: 带 Transfer 能发", ok >= 0, ok);

    // 负对照：只清通用位（Transfer 被收窄掉），权利一位不动。
    const i64 m0 = usr::sys1(usr::Nr_cap_rights_get, static_cast<u64>(pay[0]));
    const i64 nr = usr::sys2(usr::Nr_cap_rights_limit, static_cast<u64>(pay[0]),
                             static_cast<u64>(m0) & kRightsMask);
    report("scm: 收窄掉 Transfer = 0", nr == 0, nr);
    const i64 denied = usr::sys3(usr::Nr_sendmsg, static_cast<u64>(sv[1]),
                                 reinterpret_cast<u64>(&mh), 0);
    report("scm: 缺 Transfer 时 sendmsg = -EPERM(-1)", denied == -1, denied);

    // 失败不得改状态：被拒之后那个 fd 必须仍然可用。
    const i64 still = usr::sys1(usr::Nr_cap_rights_get, static_cast<u64>(pay[0]));
    report("scm: 被拒后源 fd 仍可用", still >= 0, still);

    (void)usr::sys1(usr::Nr_close, static_cast<u64>(pay[0]));
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(pay[1]));
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(sv[0]));
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(sv[1]));
}

/* 通用位收窄【不该】影响操作：把通用位清 0、权利全保留之后，
 * lseek 与 fstat 必须仍然成功。这条守的是"通用位与权利解耦"这个不变量本身。 */
static void check_generic_narrowing_keeps_ops() noexcept
{
    const i64 fd = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                             reinterpret_cast<u64>("/hello.txt"), 0, 0);
    report("generic: openat 得到 fd", fd >= 3, fd);
    if (fd < 3) { return; }

    const i64 m0 = usr::sys1(usr::Nr_cap_rights_get, static_cast<u64>(fd));
    report("generic: 读回掩码非负", m0 >= 0, m0);

    // 只清通用位，权利一位不动。
    const i64 r = usr::sys2(usr::Nr_cap_rights_limit, static_cast<u64>(fd),
                            static_cast<u64>(m0) & kRightsMask);
    report("generic: 只清通用位 = 0", r == 0, r);

    const i64 sk = usr::sys3(usr::Nr_lseek, static_cast<u64>(fd), 0, 0);
    report("generic: 清通用位后 lseek 仍成功", sk >= 0, sk);

    unsigned char st[128] = {};
    const i64 fs = usr::sys2(usr::Nr_fstat, static_cast<u64>(fd), reinterpret_cast<u64>(st));
    report("generic: 清通用位后 fstat 仍成功", fs == 0, fs);

    (void)usr::sys1(usr::Nr_close, static_cast<u64>(fd));
}

/* 列目录要 Dir::Read（参见 ADR-0014 的派生基线：Lookup 派生的子目录上限是 {Lookup, Read}）。
 * 三格：未收窄能列 / 只留 Lookup 必须拒 / 拒的理由必须是 -EBADF。 */
static void check_dir_read_right() noexcept
{
    const i64 fd = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                             reinterpret_cast<u64>("/"), 0x10000, 0);   // O_DIRECTORY
    report("dir: 打开目录得到 fd", fd >= 3, fd);
    if (fd < 3) { return; }

    unsigned char buf[512] = {};
    const i64 all = usr::sys3(usr::Nr_getdents64, static_cast<u64>(fd),
                              reinterpret_cast<u64>(buf), sizeof(buf));
    report("dir: 未收窄能列目录", all >= 0, all);

    const i64 dm0 = usr::sys1(usr::Nr_cap_rights_get, static_cast<u64>(fd));
    const i64 r1 = usr::sys2(usr::Nr_cap_rights_limit, static_cast<u64>(fd), (static_cast<u64>(dm0) & kGenericMask) | 0x01u);  // 只留 Lookup（通用位保留）
    report("dir: 收窄到只留 Lookup = 0", r1 == 0, r1);

    const i64 denied = usr::sys3(usr::Nr_getdents64, static_cast<u64>(fd),
                                 reinterpret_cast<u64>(buf), sizeof(buf));
    report("dir: 缺 Read 时列目录 < 0", denied < 0, denied);
    report("dir: 拒的理由是 -EBADF", denied == -9, denied);

    (void)usr::sys1(usr::Nr_close, static_cast<u64>(fd));
}

/* 路径穿越要 Dir::Lookup（参见 ADR-0014 的派生基线：Lookup 派生的子目录上限是
 * {Lookup, Read}，两者分工不同）。两格：只留 Lookup 能穿过去打开子文件；只留 Read
 * （缺 Lookup）必须被拒。守的是 openat_perm_of 里那道 p_lookup 闸门 —— 变异矩阵里
 * 把 p_lookup 改成恒真，全套判据都没有变红，这两格就是补那个缺口的。 */
/* newfstatat 必须走和 openat 同一套路径解析：认 dirfd、认 cwd、查目录能力。
 * 三格正对照盯"能按名字找到"，两格负对照盯"没有 Lookup 就必须拒"。 */
static void check_fstatat_paths() noexcept
{
    unsigned char st[128] = {};
    const i64 a = usr::sys4(usr::Nr_newfstatat, static_cast<u64>(-100),
                            reinterpret_cast<u64>("/hello.txt"),
                            reinterpret_cast<u64>(st), 0);
    report("fstatat: AT_FDCWD + 绝对路径 = 0", a == 0, a);
    //  st_mode 是 32 位小端：字节 16 是低 8 位（0x81A4 的 0xA4），
    //  文件类型位在字节 17 的高四位（0x81 的 0x8）。
    report("fstatat: 权限段是普通文件", (st[17] & 0xF0u) == 0x80u, st[17]);

    const i64 d = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                            reinterpret_cast<u64>("/"), 0x10000, 0);
    report("fstatat: 打开根目录 fd", d >= 3, d);
    if (d >= 3) {
        const i64 b = usr::sys4(usr::Nr_newfstatat, static_cast<u64>(d),
                                reinterpret_cast<u64>("hello.txt"),
                                reinterpret_cast<u64>(st), 0);
        report("fstatat: 目录 fd + 相对路径 = 0", b == 0, b);
    }

    // cwd：切到 /bin 之后用相对名，必须 stat 到 /bin/echo（以前会从根去找 /echo）。
    const i64 cd = usr::sys1(usr::Nr_chdir, reinterpret_cast<u64>("/bin"));
    report("fstatat: chdir /bin = 0", cd == 0, cd);
    const i64 c = usr::sys4(usr::Nr_newfstatat, static_cast<u64>(-100),
                            reinterpret_cast<u64>("echo"),
                            reinterpret_cast<u64>(st), 0);
    report("fstatat: chdir 后相对路径 = 0", c == 0, c);
    (void)usr::sys1(usr::Nr_chdir, reinterpret_cast<u64>("/"));

    const i64 e = usr::sys4(usr::Nr_newfstatat, static_cast<u64>(-100),
                            reinterpret_cast<u64>("/no/such/file"),
                            reinterpret_cast<u64>(st), 0);
    report("fstatat: 不存在 = -ENOENT(-2)", e == -2, e);

    const i64 f = usr::sys4(usr::Nr_newfstatat, static_cast<u64>(-100),
                            reinterpret_cast<u64>("/hello.txt"), 0, 0);
    report("fstatat: statbuf 为空 = -EFAULT(-14)", f == -14, f);

    const i64 g = usr::sys4(usr::Nr_newfstatat, static_cast<u64>(-100),
                            reinterpret_cast<u64>("/hello.txt"),
                            reinterpret_cast<u64>(st), 0x1000);
    report("fstatat: 未支持的 flags = -EINVAL(-22)", g == -22, g);

    // 没有 Lookup 的目录能力不得 stat 它的子文件。
    if (d >= 3) {
        const i64 m = usr::sys1(usr::Nr_cap_rights_get, static_cast<u64>(d));
        const u64 keep = static_cast<u64>(m) & kGenericMask;
        const i64 r = usr::sys2(usr::Nr_cap_rights_limit, static_cast<u64>(d), keep | 0x02u);
        report("fstatat: 收窄到只留 Read = 0", r == 0, r);
        const i64 h = usr::sys4(usr::Nr_newfstatat, static_cast<u64>(d),
                                reinterpret_cast<u64>("hello.txt"),
                                reinterpret_cast<u64>(st), 0);
        report("fstatat: 缺 Lookup = -EACCES(-13)", h == -13, h);
        (void)usr::sys1(usr::Nr_close, static_cast<u64>(d));
    }
}

static void check_dir_lookup_traversal() noexcept
{
    const i64 d1 = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                             reinterpret_cast<u64>("/"), 0x10000, 0);
    const i64 d2 = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                             reinterpret_cast<u64>("/"), 0x10000, 0);
    report("lookup: 打开两个目录 fd", d1 >= 3 && d2 >= 3, d1);
    if (d1 < 3 || d2 < 3) { return; }

    const i64 m = usr::sys1(usr::Nr_cap_rights_get, static_cast<u64>(d1));
    const u64 keep_gen = static_cast<u64>(m) & kGenericMask;

    // 只留 Lookup：应当能穿过去打开子文件（File 上限由派生基线给出）。
    const i64 r1 = usr::sys2(usr::Nr_cap_rights_limit, static_cast<u64>(d1), keep_gen | 0x01u);
    report("lookup: 只留 Lookup = 0", r1 == 0, r1);
    const i64 f1 = usr::sys4(usr::Nr_openat, static_cast<u64>(d1),
                             reinterpret_cast<u64>("hello.txt"), 0, 0);
    report("lookup: 只留 Lookup 时 openat 子文件 >= 3", f1 >= 3, f1);
    if (f1 >= 3) { (void)usr::sys1(usr::Nr_close, static_cast<u64>(f1)); }

    // 只留 Read（缺 Lookup）：必须 -EACCES。
    const i64 r2 = usr::sys2(usr::Nr_cap_rights_limit, static_cast<u64>(d2), keep_gen | 0x02u);
    report("lookup: 只留 Read = 0", r2 == 0, r2);
    const i64 f2 = usr::sys4(usr::Nr_openat, static_cast<u64>(d2),
                             reinterpret_cast<u64>("hello.txt"), 0, 0);
    report("lookup: 缺 Lookup 时 openat 子文件 = -EACCES(-13)", f2 == -13, f2);

    (void)usr::sys1(usr::Nr_close, static_cast<u64>(d1));
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(d2));
}

/* 一格：用给定的控制块发一条 2 字节消息再收回来，把两边的返回值与收到的 fd 带出来。
 * 控制块由调用方按 20 字节 cmsghdr 布局填好（cmsg_len / SOL_SOCKET / SCM_RIGHTS / fd）。 */
struct Ctrl_case { i64 sent; i64 got; u32 fd; };

[[nodiscard]] static Ctrl_case ipc_ctrl_case(u64 ctl_va, u64 ctl_len) noexcept
{
    Ctrl_case r{ -1, -1, 0 };
    u32 sv[2] = { 0, 0 };
    if (usr::sys4(usr::Nr_socketpair, 1, 0, 0, reinterpret_cast<u64>(sv)) != 0) { return r; }
    char payload[2] = { 'e', 'd' };
    Iovec iov{ reinterpret_cast<u64>(payload), 2 };
    Msghdr mh{};
    mh.iov = reinterpret_cast<u64>(&iov);
    mh.iovlen = 1;
    mh.control = ctl_va;
    mh.controllen = ctl_len;
    r.sent = usr::sys3(usr::Nr_sendmsg, static_cast<u64>(sv[1]),
                       reinterpret_cast<u64>(&mh), 0);
    u8 rctl[24] = { 0 };
    char rbuf[8] = { 0 };
    Iovec riov{ reinterpret_cast<u64>(rbuf), sizeof(rbuf) };
    Msghdr rh{};
    rh.iov = reinterpret_cast<u64>(&riov);
    rh.iovlen = 1;
    rh.control = reinterpret_cast<u64>(rctl);
    rh.controllen = sizeof(rctl);
    r.got = usr::sys3(usr::Nr_recvmsg, static_cast<u64>(sv[0]),
                      reinterpret_cast<u64>(&rh), 0);
    r.fd = rd32(rctl + 16);
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(sv[0]));
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(sv[1]));
    if (r.fd >= 3) { (void)usr::sys1(usr::Nr_close, static_cast<u64>(r.fd)); }
    return r;
}


/* 缺陷 1：sendmsg 的控制块校验多少就只拷多少。
 * 把控制块放在映射页的最后 20 字节（再往后一字节就是未映射）：以前校验 20 却拷 32，
 * 内核会跨到未映射页缺页 panic。现在只拷 20，所以必须正常发出、fd 必须收得到。
 * （参见 docs/v1/代码审计-待修复问题-2026-12-04.md 第 1 条） */
static void check_scm_ctrl_page_edge() noexcept
{
    const i64 map = usr::sys2(usr::Nr_mmap, 0, 4096);
    report("ctl: mmap 一页", map > 0, map);
    if (map <= 0) { return; }
    u8* const ctl = reinterpret_cast<u8*>(static_cast<u64>(map) + 4096 - 20);
    u64* const w64 = reinterpret_cast<u64*>(ctl);
    u32* const w32 = reinterpret_cast<u32*>(ctl);
    u32 pay[2] = { 0, 0 };
    if (usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(pay), 0) != 0) {
        report("ctl: pipe2 成功", false, -1);
        return;
    }
    w64[0] = 20;                      // cmsg_len
    w32[2] = 1;                       // SOL_SOCKET
    w32[3] = 1;                       // SCM_RIGHTS
    w32[4] = pay[0];                  // 要交出去的 fd
    const Ctrl_case a = ipc_ctrl_case(reinterpret_cast<u64>(ctl), 20);
    report("ctl: 页尾 20 字节控制块能发出去", a.sent >= 0, a.sent);
    report("ctl: 对端收到 2 字节", a.got == 2, a.got);
    report("ctl: 对端收到的 fd 可用", a.fd >= 3, static_cast<i64>(a.fd));
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(pay[0]));
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(pay[1]));
}


/* 一格：灌满队列后连续失败 times 次（每次都会复制一份能力），排空队列，再发一次带
 * 能力的消息。若失败不归还副本，能力槽会被漏光，最后一次发送会失败。 */
[[nodiscard]] static i64 ipc_leak_probe(u64 times) noexcept
{
    u32 sv[2] = { 0, 0 };
    if (usr::sys4(usr::Nr_socketpair, 1, 0, 0, reinterpret_cast<u64>(sv)) != 0) { return -1; }
    u32 pay[2] = { 0, 0 };
    if (usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(pay), 0) != 0) { return -1; }
    u8 ctl[24] = { 0 };
    u64* const p0 = reinterpret_cast<u64*>(ctl);
    u32* const p1 = reinterpret_cast<u32*>(ctl);
    p0[0] = 20; p1[2] = 1; p1[3] = 1; p1[4] = pay[0];
    char payload[2] = { 'x', 'y' };
    Iovec iov{ reinterpret_cast<u64>(payload), 2 };
    Msghdr mh{};
    mh.iov = reinterpret_cast<u64>(&iov);
    mh.iovlen = 1;

    //  先把队列灌满（不带能力地发，直到写不进去）。
    i64 full = 0;
    for (u64 i = 0; i < 64 && full >= 0; ++i) {
        full = usr::sys3(usr::Nr_sendmsg, static_cast<u64>(sv[1]), reinterpret_cast<u64>(&mh), 0);
    }
    //  再连打 times 次带能力的失败发送。
    mh.control = reinterpret_cast<u64>(ctl);
    mh.controllen = sizeof(ctl);
    for (u64 i = 0; i < times; ++i) {
        (void)usr::sys3(usr::Nr_sendmsg, static_cast<u64>(sv[1]), reinterpret_cast<u64>(&mh), 0);
    }
    //  排空队列。
    char sink[16] = { 0 };
    Iovec riov{ reinterpret_cast<u64>(sink), sizeof(sink) };
    Msghdr rh{};
    rh.iov = reinterpret_cast<u64>(&riov);
    rh.iovlen = 1;
    for (u64 i = 0; i < 64; ++i) {
        if (usr::sys3(usr::Nr_recvmsg, static_cast<u64>(sv[0]), reinterpret_cast<u64>(&rh), 0) < 0) {
            break;
        }
    }
    //  最后：带能力的发送必须仍然成功。
    const i64 again = usr::sys3(usr::Nr_sendmsg, static_cast<u64>(sv[1]),
                                reinterpret_cast<u64>(&mh), 0);
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(pay[0]));
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(pay[1]));
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(sv[0]));
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(sv[1]));
    return again;
}


/* 缺陷 2：sendmsg 失败不得泄漏临时能力副本。
 * 能力槽上限是 256，一个进程最多 32 个 fd，所以失败 300 次足以把槽漏光。
 * （参见 docs/v1/代码审计-待修复问题-2026-12-04.md 第 5 条） */
static void check_scm_fail_no_cap_leak() noexcept
{
    const i64 again = ipc_leak_probe(300);
    report("leak: 失败 300 次后仍能带能力发送", again >= 0, again);
}


/* 一格：发一条消息；控制缓冲由调用方给（0 表示不带能力）。 */
[[nodiscard]] static i64 ipc_send_msg(u64 sock, const char* p, u64 len,
                                      u64 ctl_va, u64 ctl_len) noexcept
{
    Iovec iov{ reinterpret_cast<u64>(p), len };
    Msghdr mh{};
    mh.iov = reinterpret_cast<u64>(&iov);
    mh.iovlen = 1;
    mh.control = ctl_va;
    mh.controllen = ctl_len;
    return usr::sys3(usr::Nr_sendmsg, sock, reinterpret_cast<u64>(&mh), 0);
}


/* 一格：收一条消息；接收向量与控制缓冲的【地址】由调用方给，好故意传坏地址。
 * iov_va 是那个 Iovec 结构本身的地址，buf_va 是数据缓冲的地址。 */
[[nodiscard]] static i64 ipc_recv_msg(u64 sock, u64 iov_va, u64 buf_va, u64 room,
                                      u64 ctl_va, u64 ctl_len) noexcept
{
    Iovec iov{ buf_va, room };
    Msghdr mh{};
    //  iov_va 传 0 表示"用这个局部的 Iovec"；传别的值表示"就用那个地址"（好传坏地址）。
    mh.iov = (iov_va != 0) ? iov_va : reinterpret_cast<u64>(&iov);
    mh.iovlen = 1;
    mh.control = ctl_va;
    mh.controllen = ctl_len;
    return usr::sys3(usr::Nr_recvmsg, sock, reinterpret_cast<u64>(&mh), 0);
}


/* 缺陷 3 的 (a)(b)：坏接收向量指针、坏控制缓冲指针，都不能把消息丢掉。
 * 以前是先出队再校验，指针一坏消息就没了。现在校验在出队之前。
 * （参见 docs/v1/代码审计-待修复问题-2026-12-04.md 第 6 条） */
static void check_recvmsg_badptr_no_loss() noexcept
{
    u32 sv[2] = { 0, 0 };
    if (usr::sys4(usr::Nr_socketpair, 1, 0, 0, reinterpret_cast<u64>(sv)) != 0) {
        report("nostore: socketpair 成功", false, -1);
        return;
    }
    char payload[2] = { 'n', 'l' };
    char buf[8] = { 0 };
    const u64 buf_va = reinterpret_cast<u64>(&buf);
    const u64 good_iov = 0;      // 0 表示让助手用它自己的 Iovec（正常路径）

    //  (a) 坏接收向量指针。
    (void)ipc_send_msg(static_cast<u64>(sv[1]), payload, 2, 0, 0);
    const i64 bad_iov = ipc_recv_msg(static_cast<u64>(sv[0]), 0x1000, buf_va, sizeof(buf), 0, 0);
    report("nostore: 坏接收向量指针 = -EFAULT(-14)", bad_iov == -14, bad_iov);
    const i64 ok1 = ipc_recv_msg(static_cast<u64>(sv[0]), good_iov, buf_va, sizeof(buf), 0, 0);
    report("nostore: 坏指针之后消息仍在", ok1 == 2, ok1);

    //  (b) 带能力的消息 + 坏控制缓冲指针。
    u32 pay[2] = { 0, 0 };
    if (usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(pay), 0) != 0) {
        report("nostore: pipe2 成功", false, -1);
        return;
    }
    u8 ctl[24] = { 0 };
    u64* const p0 = reinterpret_cast<u64*>(ctl);
    u32* const p1 = reinterpret_cast<u32*>(ctl);
    p0[0] = 20; p1[2] = 1; p1[3] = 1; p1[4] = pay[0];
    (void)ipc_send_msg(static_cast<u64>(sv[1]), payload, 2,
                       reinterpret_cast<u64>(ctl), sizeof(ctl));
    const i64 bad_ctl = ipc_recv_msg(static_cast<u64>(sv[0]), 0x1000, buf_va,
                                     sizeof(buf), 0x1000, sizeof(ctl));
    report("nostore: 坏控制缓冲指针 = -EFAULT(-14)", bad_ctl == -14, bad_ctl);
    u8 rctl[24] = { 0 };
    const i64 ok2 = ipc_recv_msg(static_cast<u64>(sv[0]), good_iov, buf_va, sizeof(buf),
                                 reinterpret_cast<u64>(rctl), sizeof(rctl));
    report("nostore: 坏控制指针之后消息仍在", ok2 == 2, ok2);
    const u32 got_fd = rd32(rctl + 16);
    report("nostore: 能力也还在", got_fd >= 3, static_cast<i64>(got_fd));
    if (got_fd >= 3) { (void)usr::sys1(usr::Nr_close, static_cast<u64>(got_fd)); }

    (void)usr::sys1(usr::Nr_close, static_cast<u64>(pay[0]));
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(pay[1]));
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(sv[0]));
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(sv[1]));
}


/* 缺陷 3 的 (c)：fd 表满时收一条【带能力】的消息，必须在出队前就失败。
 * 判据不比对返回值（改前改后都是 -24），要比的是"腾出 fd 之后消息还在不在"。
 * （参见 docs/v1/代码审计-待修复问题-2026-12-04.md 第 6 条） */
static void check_recvmsg_fd_full_no_loss() noexcept
{
    u32 sv[2] = { 0, 0 };
    if (usr::sys4(usr::Nr_socketpair, 1, 0, 0, reinterpret_cast<u64>(sv)) != 0) {
        report("nofd: socketpair 成功", false, -1);
        return;
    }
    u32 pay[2] = { 0, 0 };
    if (usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(pay), 0) != 0) {
        report("nofd: pipe2 成功", false, -1);
        return;
    }
    u8 ctl[24] = { 0 };
    u64* const p0 = reinterpret_cast<u64*>(ctl);
    u32* const p1 = reinterpret_cast<u32*>(ctl);
    p0[0] = 20; p1[2] = 1; p1[3] = 1; p1[4] = pay[0];

    //  把 fd 表灌满：最后一个失败的 openat 回 -EMFILE，前一个成功的是最后拿到的 fd。
    i64 last_ok = 0;
    i64 last = 0;
    for (u64 i = 0; i < 40; ++i) {
        const i64 f = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                                reinterpret_cast<u64>("/hello.txt"), 0, 0);
        if (f < 0) { last = f; break; }
        last_ok = f;
    }
    report("nofd: fd 表能灌满 = -EMFILE(-24)", last == -24, last);

    char payload[2] = { 'f', 'd' };
    (void)ipc_send_msg(static_cast<u64>(sv[1]), payload, 2,
                       reinterpret_cast<u64>(ctl), sizeof(ctl));
    char buf[8] = { 0 };
    u8 rctl[24] = { 0 };
    const i64 full_r = ipc_recv_msg(static_cast<u64>(sv[0]), 0, reinterpret_cast<u64>(&buf),
                                    sizeof(buf), reinterpret_cast<u64>(rctl), sizeof(rctl));
    report("nofd: fd 表满时收 = -EMFILE(-24)", full_r == -24, full_r);

    //  腾出一个 fd，再收一次：消息必须还在。
    if (last_ok >= 3) { (void)usr::sys1(usr::Nr_close, static_cast<u64>(last_ok)); }
    const i64 ok = ipc_recv_msg(static_cast<u64>(sv[0]), 0, reinterpret_cast<u64>(&buf),
                                sizeof(buf), reinterpret_cast<u64>(rctl), sizeof(rctl));
    report("nofd: 腾出 fd 之后消息仍在", ok == 2, ok);

    (void)usr::sys1(usr::Nr_close, static_cast<u64>(pay[0]));
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(pay[1]));
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(sv[0]));
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(sv[1]));
}


/* SCM_RIGHTS 传不出去的那种 fd（参见 ADR-0025）：控制台没有能力对象，没有东西可复制。
 * 这条守的是"拿 console 去发"必须回 -EBADF，而不是静默把空能力发出去。
 * 注意：同一函数里另一条失败（复制槽位失败）在 Max_fds=32 与 Slot_count=256 之下
 * 从用户态到不了，已登记在已知限制清单里，不在这里硬造。 */
static void check_scm_console_fd_rejected() noexcept
{
    u32 sv[2] = { 0, 0 };
    if (usr::sys4(usr::Nr_socketpair, 1, 0, 0, reinterpret_cast<u64>(sv)) != 0) {
        report("scm2: socketpair 成功", false, -1);
        return;
    }
    u8 ctl[24] = { 0 };
    u64* const p0 = reinterpret_cast<u64*>(ctl);
    u32* const p1 = reinterpret_cast<u32*>(ctl);
    p0[0] = 20;                       // cmsg_len
    p1[2] = 1;                        // SOL_SOCKET
    p1[3] = 1;                        // SCM_RIGHTS
    p1[4] = 1;                        // 控制台 fd：没有能力对象
    char payload[4] = { 'n', 'o', 0, 0 };
    Iovec iov{ reinterpret_cast<u64>(payload), 2 };
    Msghdr mh{};
    mh.iov = reinterpret_cast<u64>(&iov);
    mh.iovlen = 1;
    mh.control = reinterpret_cast<u64>(ctl);
    mh.controllen = sizeof(ctl);

    const i64 r = usr::sys3(usr::Nr_sendmsg, static_cast<u64>(sv[1]),
                            reinterpret_cast<u64>(&mh), 0);
    report("scm2: 终端 fd 无 Transfer = -EPERM", r == -1, r);

    // 失败不得留下半发送状态：对端读不到东西（空队列回 -EAGAIN）。
    u8 rmh[56] = { 0 };
    const i64 got = usr::sys3(usr::Nr_recvmsg, static_cast<u64>(sv[0]),
                              reinterpret_cast<u64>(rmh), 0);
    report("scm2: 被拒后消息未发出 = -EAGAIN(-11)", got == -11, got);

    // 被拒不得弄坏控制台：零长度写必须成功。
    const i64 w = usr::sys3(usr::Nr_write, 1, reinterpret_cast<u64>("x"), 0);
    report("scm2: 被拒后控制台仍可用 = 0", w == 0, w);

    (void)usr::sys1(usr::Nr_close, static_cast<u64>(sv[0]));
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(sv[1]));
}

/* openat 的第一个参数不是目录时必须回 ENOTDIR。
 * 正对照放在这里是有意的：只验"文件 fd 当 dirfd 要报错"的话，
 * 一个"一律回 -20"的实现也能通过，所以必须同时验"目录 fd 当 dirfd 能打开子文件"。 */
static void check_openat_notdir() noexcept
{
    const i64 f = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                            reinterpret_cast<u64>("/hello.txt"), 0, 0);
    report("notdir: 先打开一个文件", f >= 3, f);
    if (f < 3) { return; }

    const i64 bad = usr::sys4(usr::Nr_openat, static_cast<u64>(f),
                              reinterpret_cast<u64>("x"), 0, 0);
    report("notdir: 文件 fd 当 dirfd = -ENOTDIR(-20)", bad == -20, bad);

    const i64 dir = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                              reinterpret_cast<u64>("/"), 0x10000, 0);
    const i64 good = dir >= 3
        ? usr::sys4(usr::Nr_openat, static_cast<u64>(dir),
                    reinterpret_cast<u64>("hello.txt"), 0, 0)
        : -1;
    report("notdir: 目录 fd 当 dirfd 能打开子文件", good >= 3, good);

    if (good >= 3) { (void)usr::sys1(usr::Nr_close, static_cast<u64>(good)); }
    if (dir >= 3) { (void)usr::sys1(usr::Nr_close, static_cast<u64>(dir)); }
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(f));
}

/* `unlinkat` 的 AT_REMOVEDIR 走 rmdir 语义（参见 V14 验收记录第五节第 2 条的修订）。
 * 四格：空目录能删 / 文件当 rmdir 目标必须 ENOTDIR / 非空目录必须 ENOTEMPTY / 不存在的路径必须 ENOENT。
 * 之前这里一律回 EINVAL（flags 非 0 就拒），busybox 的 rmdir 拿不到可用的 errno。 */
static void check_unlinkat_removedir() noexcept
{
    constexpr u64 kAtRemovedir = 0x200;
    const i64 mk = usr::sys3(usr::Nr_mkdirat, static_cast<u64>(-100),
                             reinterpret_cast<u64>("/rmdir_a"), 0x1ED);
    report("rmdir: mkdirat 成功", mk == 0, mk);
    const i64 rm = usr::sys3(usr::Nr_unlinkat, static_cast<u64>(-100),
                             reinterpret_cast<u64>("/rmdir_a"), kAtRemovedir);
    report("rmdir: 空目录能删 = 0", rm == 0, rm);

    const i64 on_file = usr::sys3(usr::Nr_unlinkat, static_cast<u64>(-100),
                                  reinterpret_cast<u64>("/hello.txt"), kAtRemovedir);
    report("rmdir: 文件当目标 = -ENOTDIR(-20)", on_file == -20, on_file);

    const i64 missing = usr::sys3(usr::Nr_unlinkat, static_cast<u64>(-100),
                                  reinterpret_cast<u64>("/rmdir_zzz"), kAtRemovedir);
    report("rmdir: 不存在 = -ENOENT(-2)", missing == -2, missing);

    const i64 mk2 = usr::sys3(usr::Nr_mkdirat, static_cast<u64>(-100),
                              reinterpret_cast<u64>("/rmdir_b"), 0x1ED);
    report("rmdir: 建非空目录成功", mk2 == 0, mk2);

    /* 自 ADR-0027 起这两格能造出来了（参见 ADR-0027）：根目录与覆盖层里建出来的目录可写，
     * 所以"非空目录"造得出来。下面四格把 ENOTEMPTY 钉住，并带一格正对照
     * （空掉之后必须能删），否则"所有 rmdir 都回 -39"的实现也能过。 */
    const i64 nf = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                             reinterpret_cast<u64>("/rmdir_b/f"),
                             0x41, /* O_CREAT|O_WRONLY */
                             0x1A4);
    report("rmdir: 在子目录里建文件成功（ADR-0027 之后可造）", nf >= 3, nf);
    if (nf >= 3) { (void)usr::sys1(usr::Nr_close, static_cast<u64>(nf)); }
    const i64 rm_ne = usr::sys3(usr::Nr_unlinkat, static_cast<u64>(-100),
                                reinterpret_cast<u64>("/rmdir_b"), kAtRemovedir);
    report("rmdir: 非空目录 = -ENOTEMPTY(-39)", rm_ne == -39, rm_ne);
    const i64 uf = usr::sys3(usr::Nr_unlinkat, static_cast<u64>(-100),
                             reinterpret_cast<u64>("/rmdir_b/f"), 0);
    report("rmdir: 清掉子文件 = 0", uf == 0, uf);
    const i64 rm_ok = usr::sys3(usr::Nr_unlinkat, static_cast<u64>(-100),
                                reinterpret_cast<u64>("/rmdir_b"), kAtRemovedir);
    report("rmdir: 空掉之后能删 = 0（正对照）", rm_ok == 0, rm_ok);

    /* 历史痕迹（保留）：这两格曾经造不出来，根因与修法如下。
     * ① 非空目录回 ENOTEMPTY：在【新建的覆盖层目录】里创建任何东西都回 -EACCES
     *    （mkdirat 与 open(O_CREAT) 都试过）。根因已查明：
     *    `resolve_path` 的跨层规则一旦发现"父目录不是起点"就把 `derived` 置真，
     *    而 `create` / `write` / `unlink` 都写着 `!derived && ...`，于是跨一层就一律拒写；
     *    另一条路（先 open 子目录拿一个目录 fd 再在它里面建）也走不通，因为
     *    `openat_existing_dir` 只装 `Dir_lookup_read`，那组权利不含 `Create`。
     *    两路都堵死，所以全系统只有 `/` 可写。
     *    根因不是编码错误：ADR-0014 的派生基线表（参见 ADR-0014）里没有一行能派生出可写的子目录，
     *    代码照着表实现，于是"跨层即只读"被写成了注释里的既定行为。
     *    改动它等于改契约（要给 ADR-0014 补一行，或改 `resolve_path` 的语义；参见 ADR-0014），
     *    ADR-0027 已把这条修掉（参见 ADR-0027）：权威沿派生链逐跳取交集，不再按路径深浅清零，
     *    并给派生基线补了可写目录一行。于是"非空目录"造得出来，判据见上面四格。
     * ② 归档目录：实测 rmdir("/bin") 回 -ENOTEMPTY(-39) 而不是 -EROFS(-30)。
     *    /bin 本来就非空，POSIX 下这两个 errno 的先后是实现定义的，所以期望本身有歧义，
     *    不作为判据（写一个歧义的判据比不写更糟）。
     *    实现的实际顺序是 存在、非目录、根 EBUSY、归档只读、缺 Unlink、非空，依次判定，
     *    也就是只读存储先回答；这与"只读文件系统先回 EROFS"的通行做法一致，
     *    因此把当前顺序记为有意为之，而不是缺陷（参见 ADR-0025）。 */
}

/* fd 表满与通道表满的 errno 必须分清：进程 fd 表满回 EMFILE，通道表满回 ENFILE。
 * 之前只有通道表满那一半有判据（参见 Makefile 里 t22 那段门禁），进程 fd 表满一直没有判据。 */
static void check_emfile_shape() noexcept
{
    i64 held[32] = {};
    int n = 0;
    i64 last = 0;
    for (int k = 0; k < 32 && n < 32; ++k) {
        last = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                         reinterpret_cast<u64>("/hello.txt"), 0, 0);
        if (last < 0) { break; }
        held[n++] = last;
    }
    report("emfile: 一直开到 fd 表满", last < 0, last);
    report("emfile: 表满回 -EMFILE(-24)", last == -24, last);
    for (int k = 0; k < n; ++k) { (void)usr::sys1(usr::Nr_close, static_cast<u64>(held[k])); }
}

/* 归档条目的 mtime 不再是 0（参见 V14 验收记录第五节第 3 条：时间戳恒 0 曾是已登记偏离）。
 * cpio 头的 mtime 字段现在会被解析；构建期写的是 Makefile 里的 ARCHIVE_MTIME 固定值
 * （可复现构建），所以判据不写死具体数值，只要求"看起来像一个真实时间戳"。 */
static void check_archive_mtime() noexcept
{
    const i64 fd = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                             reinterpret_cast<u64>("/hello.txt"), 0, 0);
    report("mtime: openat(/hello.txt) 得到 fd", fd >= 3, fd);
    if (fd < 3) { return; }
    unsigned char st[128] = {};
    const i64 rc = usr::sys2(usr::Nr_fstat, static_cast<u64>(fd),
                             reinterpret_cast<u64>(st));
    report("mtime: fstat 成功", rc == 0, rc);
    u64 mt = 0;
    for (int k = 7; k >= 0; --k) { mt = (mt << 8) | st[88 + k]; }     // st_mtime@88
    report("mtime: 归档条目的 mtime 不是 0", mt != 0, static_cast<i64>(mt));
    report("mtime: mtime 像一个真实时间戳（>= 1e9）", mt >= 1000000000ull, static_cast<i64>(mt));
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(fd));
}

/* 路径深浅不得冒充权威（参见 ADR-0027）：权威来自起点能力，不来自路径写法。
 * 四格：路径形式能建 / 只读 dirfd 也能建 / 上界没有 Create 时仍拒 / 只读存储仍 -EROFS。 */
static void check_write_beyond_root() noexcept
{
    const i64 mk = usr::sys3(usr::Nr_mkdirat, static_cast<u64>(-100),
                             reinterpret_cast<u64>("/zzz"), 0o755);
    report("deep: mkdirat(/zzz) = 0", mk == 0, mk);

    const i64 f1 = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                             reinterpret_cast<u64>("/zzz/f"), 0x40 | 0x1, 0);
    report("deep: 子目录里建文件 >= 3", f1 >= 3, f1);
    if (f1 >= 3) { (void)usr::sys1(usr::Nr_close, static_cast<u64>(f1)); }

    const i64 dfd = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                              reinterpret_cast<u64>("/zzz"), 0x10000, 0);
    report("deep: 打开子目录拿 dirfd >= 3", dfd >= 3, dfd);
    if (dfd < 3) { return; }

    const i64 mk2 = usr::sys3(usr::Nr_mkdirat, static_cast<u64>(dfd),
                              reinterpret_cast<u64>("sub"), 0o755);
    report("deep: 只读 dirfd 仍可 mkdirat = 0", mk2 == 0, mk2);

    const i64 m = usr::sys1(usr::Nr_cap_rights_get, static_cast<u64>(dfd));
    const u64 keep = (static_cast<u64>(m) & kGenericMask) | 0x03u;      // Lookup|Read，通用位保留
    const i64 r = usr::sys2(usr::Nr_cap_rights_limit, static_cast<u64>(dfd), keep);
    report("deep: 收窄到 Lookup|Read = 0", r == 0, r);

    const i64 bad = usr::sys4(usr::Nr_openat, static_cast<u64>(dfd),
                              reinterpret_cast<u64>("g"), 0x40 | 0x1, 0);
    report("deep: 上界没有 Create 时建文件 = -EACCES", bad == -13, bad);
    const i64 bad2 = usr::sys3(usr::Nr_mkdirat, static_cast<u64>(dfd),
                               reinterpret_cast<u64>("sub2"), 0o755);
    report("deep: 上界没有 Create 时 mkdirat = -EACCES", bad2 == -13, bad2);
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(dfd));

    const i64 ro = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                             reinterpret_cast<u64>("/bin/zzz"), 0x40 | 0x1, 0);
    report("deep: 归档里创建 = -EROFS(-30)", ro == -30, ro);
}

/* fd 表没有两个空位时，socketpair 必须在【建通道之前】失败。
 * 判据：填满 fd 表、只留一个空位，连续 30 次 socketpair 都必须回 -24；
 * 之后再腾一个空位，一次 socketpair 必须成功。
 * 通道表只有 16 个槽位，所以只要每次失败漏一个通道，30 次之后必然造不出来。 */
static void check_socketpair_no_leak_on_emfile() noexcept
{
    i64 held[32] = {};
    int n = 0;
    for (int i = 0; i < 32; ++i) {
        const i64 f = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                                reinterpret_cast<u64>("/hello.txt"), 0, 0);
        if (f < 3) { break; }
        held[n++] = f;
    }
    //  这里只要求"自己至少开到 3 个"：整条判据要的不是"很多空位"，而是
    // "腾到恰好剩一个空位"这个状态；跑到这一格时 fd 表可能已被前面的判据占了大部分。
    report("sockpair: 能开到开不出新 fd（以便腾出两个空位）", n >= 3, static_cast<i64>(n));
    if (n < 3) { return; }

    (void)usr::sys1(usr::Nr_close, static_cast<u64>(held[--n]));   // 只留一个空位

    int fails = 0;
    for (int i = 0; i < 30; ++i) {
        u32 sv[2] = { 0, 0 };
        const i64 r = usr::sys4(usr::Nr_socketpair, 0, 0, 0, reinterpret_cast<u64>(sv));
        if (r != -24) { break; }
        ++fails;
    }
    report("sockpair: 只留一个空位时 30 次都回 -EMFILE", fails == 30, static_cast<i64>(fails));

    (void)usr::sys1(usr::Nr_close, static_cast<u64>(held[--n]));   // 再腾一个
    u32 sv[2] = { 0, 0 };
    const i64 ok = usr::sys4(usr::Nr_socketpair, 0, 0, 0, reinterpret_cast<u64>(sv));
    report("sockpair: 腾出两个空位后仍能造（没漏通道）", ok == 0, ok);
    if (ok == 0) {
        (void)usr::sys1(usr::Nr_close, static_cast<u64>(sv[0]));
        (void)usr::sys1(usr::Nr_close, static_cast<u64>(sv[1]));
    }
    for (int i = 0; i < n; ++i) { (void)usr::sys1(usr::Nr_close, static_cast<u64>(held[i])); }
}

/* fork 要把打开文件描述的偏移继承过去。
 * 判据：父先读 2 字节（偏移到 2），fork；子再读 1 字节并把该字节作为退出码；
 * 父等待后再读下一字节，精确检查共享偏移到 4；不能因相邻字节相同而假绿。
 * 子进程的 ofd 表没被抄过去时，它退回私有偏移 0，读到的是第 0 个字节。 */
static void check_fork_inherits_ofd_offset() noexcept
{
    const i64 fd = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                             reinterpret_cast<u64>("/hello.txt"), 0, 0);
    if (fd < 3) { report("ofd: 打开 /hello.txt 得到 fd", false, fd); return; }

    u8 two[2] = { 0, 0 };
    const i64 n2 = usr::sys3(usr::Nr_read, static_cast<u64>(fd),
                             reinterpret_cast<u64>(two), 2);
    report("ofd: 父先读 2 字节", n2 == 2, n2);
    if (n2 != 2) { (void)usr::sys1(usr::Nr_close, static_cast<u64>(fd)); return; }

    const i64 kid = usr::sys0(usr::Nr_clone);
    if (kid == 0) {
        u8 c = 0;
        const i64 r = usr::sys3(usr::Nr_read, static_cast<u64>(fd),
                                reinterpret_cast<u64>(&c), 1);
        (void)usr::sys1(usr::Nr_exit, (r == 1) ? static_cast<u64>(c) : 0);
        for (;;) { }
    }
    if (kid < 0) { report("ofd: fork 成功", false, kid); return; }

    u64 st = 0;
    (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid), reinterpret_cast<u64>(&st), 0, 0);
    const i64 child_byte = (static_cast<i64>(st) >> 8) & 0xFF;

    u8 mine = 0;
    const i64 r2 = usr::sys3(usr::Nr_read, static_cast<u64>(fd),
                             reinterpret_cast<u64>(&mine), 1);
    const i64 shared = usr::sys3(usr::Nr_lseek, static_cast<u64>(fd), 0, 1);
    report("ofd: 子读后父再读，共享偏移精确到 4",
           r2 == 1 && child_byte == 'l' && mine == 'l' && shared == 4, shared);
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(fd));
}

/* 造一个长度为 len 的绝对路径（一个斜杠加 len-1 个小写 a），并在末尾补 NUL。
 * buf 至少要有 len+1 字节。 */
static void fill_long_path(char* buf, u64 len) noexcept
{
    buf[0] = '/';
    for (u64 i = 1; i < len; ++i) { buf[i] = 'a'; }
    buf[len] = 0;
}

/* 超长路径必须回 -ENAMETOOLONG(-36)，不能被截断后当成另一个路径。
 * 以前那个读字符串的助手只回 bool、超长只写进一个没人传的可选出参，于是超长路径
 * 被静默截断；最坏情况是 execve 执行了另一个文件。 */
static void check_path_toolong() noexcept
{
    // 内核的路径缓冲上限是 256 字节（含结尾 NUL）：255 个字符放得下，256 个放不下。
    constexpr u64 kNameCap = 256;
    char too_long[kNameCap + 2] = {};
    char at_limit[kNameCap + 2] = {};
    fill_long_path(too_long, kNameCap + 1);      // 257 个字符：放不下
    fill_long_path(at_limit, kNameCap - 1);      // 255 个字符：恰好放得下

    const i64 o = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                            reinterpret_cast<u64>(too_long), 0, 0);
    report("longpath: openat 超长 = -ENAMETOOLONG(-36)", o == -36, o);

    const i64 c = usr::sys1(usr::Nr_chdir, reinterpret_cast<u64>(too_long));
    report("longpath: chdir 超长 = -36", c == -36, c);

    const i64 m = usr::sys3(usr::Nr_mkdirat, static_cast<u64>(-100),
                            reinterpret_cast<u64>(too_long), 0);
    report("longpath: mkdirat 超长 = -36", m == -36, m);

    const i64 u = usr::sys3(usr::Nr_unlinkat, static_cast<u64>(-100),
                            reinterpret_cast<u64>(too_long), 0);
    report("longpath: unlinkat 超长 = -36", u == -36, u);

    const i64 e = usr::sys4(usr::Nr_execve, reinterpret_cast<u64>(too_long), 0, 0, 0);
    report("longpath: execve 超长 = -36", e == -36, e);

    // 边界对照：255 个字符放得下，所以不能是 -36（路径不存在，回 -ENOENT）。
    const i64 b = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                            reinterpret_cast<u64>(at_limit), 0, 0);
    report("longpath: 恰好 255 字符不被当超长", b != -36, b);
}

/* `utimensat` 的路径解析必须与 `openat` 同一套（参见 ADR-0027）：绝对路径 `/ut/f` 与
 * `chdir /ut` 之后的相对路径都要能改；归档条目仍只读；目录能力缺 Write 时回 EACCES。 */
static void check_utimens_paths() noexcept
{
    i64 ts[4] = { 0, 0, 1600000000, 0 };          // atime 秒 / 纳秒、mtime 秒 / 纳秒
    (void)usr::sys3(usr::Nr_mkdirat, static_cast<u64>(-100),
                    reinterpret_cast<u64>("/ut"), 0);
    const i64 fd = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                             reinterpret_cast<u64>("/ut/f"),
                             static_cast<u64>(0x40 | 0x2 | 0x200), 0);   // O_CREAT|O_RDWR|O_TRUNC
    report("utimens: 造出 /ut/f", fd >= 3, fd);
    if (fd >= 3) { (void)usr::sys1(usr::Nr_close, static_cast<u64>(fd)); }

    const i64 abs_p = usr::sys4(usr::Nr_utimensat, static_cast<u64>(-100),
                                reinterpret_cast<u64>("/ut/f"),
                                reinterpret_cast<u64>(ts), 0);
    report("utimens: 绝对路径 /ut/f 能改 = 0", abs_p == 0, abs_p);

    const i64 cd = usr::sys1(usr::Nr_chdir, reinterpret_cast<u64>("/ut"));
    report("utimens: chdir /ut = 0", cd == 0, cd);
    const i64 rel_p = usr::sys4(usr::Nr_utimensat, static_cast<u64>(-100),
                                reinterpret_cast<u64>("f"),
                                reinterpret_cast<u64>(ts), 0);
    report("utimens: chdir 后的相对名 f 能改 = 0", rel_p == 0, rel_p);
    (void)usr::sys1(usr::Nr_chdir, reinterpret_cast<u64>("/"));

    const i64 arch = usr::sys4(usr::Nr_utimensat, static_cast<u64>(-100),
                               reinterpret_cast<u64>("/bin/echo"),
                               reinterpret_cast<u64>(ts), 0);
    report("utimens: 归档条目 = -EROFS(-30)", arch == -30, arch);

    // 目录能力只留 Lookup（去掉 Write）后，用 fd 当 dirfd 改时间戳必须被拒。
    const i64 dfd = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                              reinterpret_cast<u64>("/ut"),
                              static_cast<u64>(0x1'0000), 0);          // O_DIRECTORY
    report("utimens: 打开 /ut 拿 dirfd", dfd >= 3, dfd);
    if (dfd >= 3) {
        const i64 m0 = usr::sys1(usr::Nr_cap_rights_get, static_cast<u64>(dfd));
        const u64 only_lookup = (static_cast<u64>(m0) & kGenericMask) | 0x01u;
        const i64 nr = usr::sys2(usr::Nr_cap_rights_limit, static_cast<u64>(dfd), only_lookup);
        report("utimens: 收窄到只剩 Lookup = 0", nr == 0, nr);
        const i64 no_w = usr::sys4(usr::Nr_utimensat, static_cast<u64>(dfd),
                                   reinterpret_cast<u64>("f"),
                                   reinterpret_cast<u64>(ts), 0);
        report("utimens: 缺 Write 时改时间戳 = -EACCES(-13)", no_w == -13, no_w);
        (void)usr::sys1(usr::Nr_close, static_cast<u64>(dfd));
    }
}

/* 对齐溢出：`align_up_page` 内部是"加一页减一"，长度接近上界时回绕成 0。
 * 三条入口（mmap / munmap / mprotect）都必须先把这种长度挡掉，
 * 否则一页没映射却回成功，或者一次空操作被当成做完了。 */
static void check_align_overflow() noexcept
{
    const u64 kPage = 4096;
    const u64 huge  = ~static_cast<u64>(0);
    const u64 edge  = huge - (kPage - 1);        // 恰好等于 max_alignable_len
    const u64 over  = huge - (kPage - 2);        // 比上界大 1，进守卫

    const i64 base0 = usr::sys2(usr::Nr_mmap, 0, kPage);
    report("alignov: 基线 mmap 一页", base0 > 0, base0);

    const i64 a = usr::sys2(usr::Nr_mmap, 0, huge);
    report("alignov: mmap(len=~0) = -ENOMEM(-12)", a == -12, a);

    const i64 b = usr::sys2(usr::Nr_mmap, 0, over);
    report("alignov: mmap(len=上界+1) = -ENOMEM(-12)", b == -12, b);

    const i64 c = usr::sys2(usr::Nr_mmap, 0, edge);
    report("alignov: mmap(len=上界) = -ENOMEM(-12)", c == -12, c);

    const i64 base1 = usr::sys2(usr::Nr_mmap, 0, kPage);
    report("alignov: 三次失败后游标未推进", base1 == base0 + static_cast<i64>(kPage), base1);

    const i64 d = usr::sys2(usr::Nr_munmap, static_cast<u64>(base0), huge);
    report("alignov: munmap(len=~0) = -EINVAL(-22)", d == -22, d);

    const i64 e = usr::sys2(usr::Nr_munmap, huge - 8, kPage);
    report("alignov: munmap(va+len 回绕) = -EINVAL(-22)", e == -22, e);

    const i64 f = usr::sys3(usr::Nr_mprotect, static_cast<u64>(base0), huge, 3);
    report("alignov: mprotect(len=~0) = -EINVAL(-22)", f == -22, f);

    const i64 g = usr::sys3(usr::Nr_mprotect, static_cast<u64>(base0), kPage, 3);
    report("alignov: 正常 mprotect 一页 = 0", g == 0, g);
}

/* POSIX：在目录里建/删/改名，要求对该目录同时有写权限与搜索（Lookup）权限。
 * 这几格守的是"口径统一"：以前 mkdirat 只查 Create、unlinkat 只查 Unlink，
 * 缺 Lookup 也能过；现在要求由 resolve_path 统一施加。 */
static void check_lookup_required_for_write() noexcept
{
    const i64 mk = usr::sys3(usr::Nr_mkdirat, static_cast<u64>(-100),
                             reinterpret_cast<u64>("/lv1"), 0o755);
    report("lookupw: 建目录 /lv1 = 0", mk == 0, mk);

    const i64 f = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                            reinterpret_cast<u64>("/lv1/f"), 0x40 | 1, 0o644);   // O_CREAT|O_WRONLY
    report("lookupw: 建 /lv1/f 得到 fd", f >= 3, f);
    if (f >= 3) { (void)usr::sys1(usr::Nr_close, static_cast<u64>(f)); }

    const i64 d1 = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                             reinterpret_cast<u64>("/lv1"), 0x10000, 0);       // O_DIRECTORY
    report("lookupw: 打开 /lv1 得到目录 fd", d1 >= 3, d1);
    const i64 m0 = usr::sys1(usr::Nr_cap_rights_get, static_cast<u64>(d1));
    report("lookupw: 读回目录掩码非负", m0 >= 0, m0);
    const i64 r1 = usr::sys2(usr::Nr_cap_rights_limit, static_cast<u64>(d1),
                             (static_cast<u64>(m0) & kGenericMask) | 0x04u);    // 只留 Create
    report("lookupw: 收窄到只留 Create = 0", r1 == 0, r1);
    const i64 mk2 = usr::sys3(usr::Nr_mkdirat, static_cast<u64>(d1),
                              reinterpret_cast<u64>("x"), 0o755);
    report("lookupw: 缺 Lookup 时 mkdirat = -EACCES(-13)", mk2 == -13, mk2);

    const i64 d2 = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                             reinterpret_cast<u64>("/lv1"), 0x10000, 0);
    const i64 m1 = usr::sys1(usr::Nr_cap_rights_get, static_cast<u64>(d2));
    const i64 r2 = usr::sys2(usr::Nr_cap_rights_limit, static_cast<u64>(d2),
                             (static_cast<u64>(m1) & kGenericMask) | 0x08u);    // 只留 Unlink
    report("lookupw: 收窄到只留 Unlink = 0", r2 == 0, r2);
    const i64 un = usr::sys3(usr::Nr_unlinkat, static_cast<u64>(d2),
                             reinterpret_cast<u64>("f"), 0);
    report("lookupw: 缺 Lookup 时 unlinkat = -EACCES(-13)", un == -13, un);

    const i64 d3 = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                             reinterpret_cast<u64>("/lv1"), 0x10000, 0);
    const i64 m2 = usr::sys1(usr::Nr_cap_rights_get, static_cast<u64>(d3));
    const i64 r3 = usr::sys2(usr::Nr_cap_rights_limit, static_cast<u64>(d3),
                             (static_cast<u64>(m2) & kGenericMask) | 0x05u);    // Lookup|Create
    report("lookupw: 收窄到 Lookup|Create = 0", r3 == 0, r3);
    const i64 mk3 = usr::sys3(usr::Nr_mkdirat, static_cast<u64>(d3),
                              reinterpret_cast<u64>("y"), 0o755);
    report("lookupw: 有 Lookup 时 mkdirat = 0（正对照）", mk3 == 0, mk3);

    /* 收尾：这三格开的目录 fd 必须还回去。
     * 不还的话它们会把后面的判据推到 -EMFILE，红的一片都不是它们自己的错。 */
    if (d1 >= 3) { (void)usr::sys1(usr::Nr_close, static_cast<u64>(d1)); }
    if (d2 >= 3) { (void)usr::sys1(usr::Nr_close, static_cast<u64>(d2)); }
    if (d3 >= 3) { (void)usr::sys1(usr::Nr_close, static_cast<u64>(d3)); }
}

extern "C" void _start(long argc, char** argv) noexcept
{
    (void)argc; (void)argv;
    g_fail = 0;
    es("b3: syscall 语义验收开始\n");
// 下面每一节对应一组编号；每节的判据都自带"能失败"的期望值（失败行会被 `make test` 的门禁抓到）。
    // ---- ① getpid / getppid：两个都要 > 0，且 pid 与后面的 set_tid_address 必须一致 ----
    const i64 pid  = usr::sys0(usr::Nr_getpid);
    const i64 ppid = usr::sys0(usr::Nr_getppid);
    report("getpid > 0", pid > 0, pid);
    report("getppid > 0", ppid > 0, ppid);

    // ---- ② set_tid_address：必须返回 tid（不是 0）----
    const i64 tid = usr::sys1(usr::Nr_set_tid_address, 0);
    report("set_tid_address == getpid", tid == pid, tid);

    // ---- ③ getcwd：要填出 "/"，且首字节就是 '/'（写坏指针/漏写 NUL 都会在这里露出来）----
    char cwd[8] = {};
    const i64 gc = usr::sys2(usr::Nr_getcwd, reinterpret_cast<u64>(cwd), sizeof(cwd));
    report("getcwd -> \"/\"", gc > 0 && cwd[0] == '/' && cwd[1] == 0, gc);

    // ---- ④ ioctl：三态可判别 —— 白名单内回 0、白名单外回 -ENOTTY ----
    u8 term[64] = {};
    const i64 io1 = usr::sys3(usr::Nr_ioctl, 1, usr::TCGETS, reinterpret_cast<u64>(term));
    report("ioctl(fd1,TCGETS) == 0", io1 == 0, io1);
    const i64 io2 = usr::sys3(usr::Nr_ioctl, 1, 0xDEAD'BEEFull, 0);
    report("ioctl(未知) == -ENOTTY", io2 == -25, io2);

    // ---- ⑤ clock_gettime：回 0，且 tv_nsec 必须 < 1e9（否则是拿 tick 当纳秒）----
    u8 ts[16] = {};
    const i64 cg = usr::sys2(usr::Nr_clock_gettime, 1 /*MONOTONIC*/, reinterpret_cast<u64>(ts));
    report("clock_gettime == 0", cg == 0, cg);
    report("clock_gettime 纳秒 < 1e9", rd64(ts + 8) < 1000000000ull,
           static_cast<i64>(rd64(ts + 8)));

    // ---- ⑥ uname：合成视图 —— sysname/machine 必须是 "Linux"/"riscv64"（偏移按 65 字节一项算）----
    char uts[390] = {};
    const i64 un = usr::sys1(usr::Nr_uname, reinterpret_cast<u64>(uts));
    report("uname == 0", un == 0, un);
    report("uname.sysname == \"Linux\"", uts[0] == 'L' && uts[1] == 'i' && uts[2] == 'n', 0);
    report("uname.machine == \"riscv64\"",
           uts[4 * 65 + 0] == 'r' && uts[4 * 65 + 1] == 'i' && uts[4 * 65 + 6] == '4', 0);

    // ---- ⑦ prlimit64：只读查询回 0 且 cur == Max_fds(32)；想改（new != 0）必须回 -EPERM（@see docs/abi/riscv64-syscalls.tsv）----
    u8 rl[16] = {};
    const i64 pl = usr::sys4(usr::Nr_prlimit64, 0, 7 /*NOFILE*/, 0, reinterpret_cast<u64>(rl));
    report("prlimit64(NOFILE) == 0", pl == 0, pl);
    report("prlimit64.cur == Max_fds(32)", rd64(rl) == 32, static_cast<i64>(rd64(rl)));
    const i64 pl2 = usr::sys4(usr::Nr_prlimit64, 0, 3, 1, 0);
    report("prlimit64(new != 0) == -EPERM", pl2 == -1, pl2);

    // ---- ⑧ Deny 表：范围外的编号必须回 -EPERM（而不是 -ENOSYS）—— 三态要分得开 ----
    const i64 su = usr::sys1(usr::Nr_setuid, 0);
    report("setuid(0) == -EPERM", su == -1, su);
    const i64 um = usr::sys1(usr::Nr_umask, 0o022);
    report("umask(022) == -EPERM", um == -1, um);

    // ---- ⑨ 未知编号必须回 -ENOSYS：这条必须保持，libc 的降级路径依赖它 ----
    const i64 eno = usr::sys0(9999);
    report("未知编号 == -ENOSYS", eno == -38, eno);

    // ---- ⑩ 文件面：open/fstat/lseek/fcntl/readv 一起验（大小、模式位、偏移三处都要对上）----
    const i64 fd = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                             reinterpret_cast<u64>("/hello.txt"), 0, 0);
    report("openat(/hello.txt) >= 3", fd >= 3, fd);
// fstat 的两个字段按固定偏移读（st_size@48、st_mode@16）：偏移错了读到的就是相邻字段的字节。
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

    // readv：两个 iovec 从偏移 6 读到底，合计 19 字节（"from the initramfs\n"）----
    char v1[7] = {};
    char v2[16] = {};
    Iovec iovs[2] = { { reinterpret_cast<u64>(v1), 6 }, { reinterpret_cast<u64>(v2), 16 } };
    const i64 rv = usr::sys3(usr::Nr_readv, static_cast<u64>(fd), reinterpret_cast<u64>(iovs), 2);
    report("readv 累计 19", rv == 19, rv);
    report("readv 第 1 段是 \"from t\"", v1[0] == 'f' && v1[1] == 'r' && v1[5] == 't', 0);

    // ---- ⑪ `dup` / `dup3`：`dup` 必须给不同的 fd；`dup3` 接到 fd 1 之后，写 1 必须进管道 ----
    const i64 d1 = usr::sys1(usr::Nr_dup, static_cast<u64>(fd));
    report("dup >= 3", d1 >= 3, d1);
    report("dup 是**不同**的 fd", d1 != fd, d1);

    u32 pfd[2] = { 0, 0 };
    const i64 p2 = usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(pfd), 0);
    report("pipe2 == 0", p2 == 0, p2);
    const i64 d3 = usr::sys3(usr::Nr_dup3, static_cast<u64>(pfd[1]), 1, 0);
    // fd 1 此时是管道的写端：写 1 必须进管道，而不是上控制台。
    const char msg[] = "redirected-to-pipe";
    const i64 w1 = (d3 == 1)
        ? usr::sys3(usr::Nr_write, 1, reinterpret_cast<u64>(msg), sizeof(msg) - 1) : -99;
    char rbuf[32] = {};
    const i64 rr = (d3 == 1)
        ? usr::sys3(usr::Nr_read, static_cast<u64>(pfd[0]), reinterpret_cast<u64>(rbuf), 31) : -99;
    const i64 cl1 = usr::sys1(usr::Nr_close, 1);   // 关掉 fd1 就回到控制台（判据也在这一条上）
    report("dup3(pipe_w, 1) == 1", d3 == 1, d3);
    report("close(1) == 0（0/1/2 也是合法 fd）", cl1 == 0, cl1);
    report("write(fd1) 走了管道", w1 == static_cast<i64>(sizeof(msg) - 1), w1);
    report("从管道读回同样字节数", rr == static_cast<i64>(sizeof(msg) - 1), rr);
    report("管道内容与写入一致", rbuf[0] == 'r' && rbuf[9] == 'd', 0);

    // ---- t13/G2：fd 0/1/2 必须是真表项（shell 的 `2>&1` 就是 `dup3(1,2)`；@see docs/v1/子代理-t13-修复说明.md）----
    const i64 w_bad = usr::sys3(usr::Nr_write, 1, reinterpret_cast<u64>(msg), 1);
    report("close(1) 之后 write(1) == -EBADF（没有串口回落）", w_bad == -9, w_bad);
    const i64 d21 = usr::sys3(usr::Nr_dup3, 2, 1, 0);        // 把标准输出接回控制台
    report("dup3(2,1) == 1（把标准输出接回控制台）", d21 == 1, d21);
    const i64 d12 = usr::sys3(usr::Nr_dup3, 1, 2, 0);        // 就是 shell 的 `2>&1`
    report("dup3(1,2) == 2（shell 的 2>&1）", d12 == 2, d12);
    char zbuf[4] = {};
    const i64 r0 = usr::sys3(usr::Nr_read, 0, reinterpret_cast<u64>(zbuf), 4);
    report("read(0) == 0（EOF；旧行为是 -EBADF）", r0 == 0, r0);
    const i64 gf1 = usr::sys3(usr::Nr_fcntl, 1, 1 /*F_GETFD*/, 0);
    report("fcntl(1, F_GETFD) == 0（fd 1 是真表项）", gf1 == 0, gf1);

    // writev：两段一起写回控制台（此处 fd 1 已经恢复成控制台）。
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

    // ---- ㉑ F3（t8）：`dup`/`dup3` 必须共享文件偏移（POSIX：共享同一个打开文件描述；@see docs/v1/子代理-t8-独立验证.md）----
    {
        const i64 f = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                                reinterpret_cast<u64>("/hello.txt"), 0, 0);
        char a[4] = {};
        const i64 r1 = usr::sys3(usr::Nr_read, static_cast<u64>(f),
                                 reinterpret_cast<u64>(a), 3);        // 前进到偏移 3
        const i64 d = usr::sys1(usr::Nr_dup, static_cast<u64>(f));
        char b[4] = {};
        const i64 r2 = usr::sys3(usr::Nr_read, static_cast<u64>(d),
                                 reinterpret_cast<u64>(b), 1);        // 必须从偏移 3 读
        report("dup 共享文件偏移（第二个 fd 从偏移 3 读到 'l'）",
               r1 == 3 && d >= 3 && r2 == 1 && b[0] == 'l', r2);
        // lseek 也要共享：在 dup 出来的 fd 上 SEEK_END，原 fd 的 SEEK_CUR 应当跟着变到 25。
        (void)usr::sys3(usr::Nr_lseek, static_cast<u64>(d), 0, 2);
        const i64 pos = usr::sys3(usr::Nr_lseek, static_cast<u64>(f), 0, 1);
        report("dup 共享偏移（一边 lseek(END)，另一边 SEEK_CUR 也到 25）", pos == 25, pos);
        (void)usr::sys1(usr::Nr_close, static_cast<u64>(f));
        (void)usr::sys1(usr::Nr_close, static_cast<u64>(d));
    }

    // ---- ㉒ F4（t8）：`wait4` 必须真的用 pid 与 options（@see docs/v1/子代理-t8-独立验证.md）----
    {
        // WNOHANG 在没有僵尸时不得阻塞：应当立刻回 0。
        const i64 k1 = usr::sys0(usr::Nr_clone);
        if (k1 == 0) { for (int i = 0; i < 40; ++i) { (void)usr::sys0(usr::Nr_sched_yield); }
                       (void)usr::sys1(usr::Nr_exit, 0); for (;;) { } }
        u64 st = 0xFFFF;
        const i64 w0 = usr::sys4(usr::Nr_wait4, static_cast<u64>(k1),
                                 reinterpret_cast<u64>(&st), 1 /*WNOHANG*/, 0);
        report("wait4(存在的子进程, WNOHANG) 未阻塞且回 0", w0 == 0, w0);
        // t11 追加：`a2` 的其它位（WUNTRACED）也要能在内核日志里看见（@see docs/v1/子代理-t11-关闭确认.md）。
        u64 st2 = 0;
        const i64 w0b = usr::sys4(usr::Nr_wait4, static_cast<u64>(k1),
                                  reinterpret_cast<u64>(&st2), 3 /*WNOHANG|WUNTRACED*/, 0);
        report("wait4(WNOHANG|WUNTRACED) 同样不阻塞（内核日志登记 options）", w0b == 0, w0b);
        // 不存在的 pid 必须回 -ECHILD（Linux 语义），而不是"随便收一个"。
        const i64 w1 = usr::sys4(usr::Nr_wait4, 9999, reinterpret_cast<u64>(&st), 1, 0);
        report("wait4(9999) == -ECHILD（按 pid 过滤）", w1 == -10, w1);
        // 指定 pid 的阻塞式收尸仍然可用：同一段把两条路径都钉住。
        const i64 w2 = usr::sys4(usr::Nr_wait4, static_cast<u64>(k1),
                                 reinterpret_cast<u64>(&st), 0, 0);
        report("wait4(成立的 pid) 收尸成功且状态为 0", w2 == k1 && ((st >> 8) & 0xFF) == 0, w2);
    }

    // ---- ㉓ F5（t8）：`openat` 必须读 flags（@see docs/v1/子代理-t8-独立验证.md）----
    {
        const i64 w1 = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                                 reinterpret_cast<u64>("/hello.txt"), 1 /*O_WRONLY*/, 0);
        report("openat(已存在文件, O_WRONLY) == -EROFS（不返回只读 fd）", w1 == -30, w1);
        // 契约变更（第二波）：fs 不再只读，所以"O_CREAT 必须回 EROFS"这条断言已经不成立 ——
// 它断的是"fs 只读"这个限制，而那个限制是被有意去掉的
// （理由与净效果见 @see docs/v1/子代理-t16-实现说明.md 第 6 节）。
// 换成三条更强的：新建必须成功、内容写得进读得出、只读边界改由归档条目承担。
        const i64 w2 = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                                 reinterpret_cast<u64>("/v14v-new"),
                                 0x40 | 0x200 | 1 /*O_CREAT|O_TRUNC|O_WRONLY*/, 0o644);
        report("openat(O_CREAT) 能新建文件并返回 fd", w2 >= 3, w2);
        {
            static char pay[4] = { 'o', 'k', '\n', 0 };
            const i64 wn = (w2 >= 3) ? usr::sys3(usr::Nr_write, static_cast<u64>(w2),
                                                 reinterpret_cast<u64>(pay), 3) : -99;
            report("新建的文件能写入 3 字节", wn == 3, wn);
            if (w2 >= 3) { (void)usr::sys1(usr::Nr_close, static_cast<u64>(w2)); }
            static char rb[8] = { ' ' };
            const i64 rf = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                                     reinterpret_cast<u64>("/v14v-new"), 0, 0);
            const i64 rn = (rf >= 3) ? usr::sys3(usr::Nr_read, static_cast<u64>(rf),
                                                 reinterpret_cast<u64>(rb), 3) : -99;
            report("新建的文件读回来是刚写的 3 字节", rn == 3 && rb[0] == 'o' && rb[1] == 'k', rn);
            if (rf >= 3) { (void)usr::sys1(usr::Nr_close, static_cast<u64>(rf)); }
        }
        const i64 w4 = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                                 reinterpret_cast<u64>("/bin/echo"), 1 /*O_WRONLY*/, 0);
        // 深度不再冒充权威（参见 ADR-0027）：权利这关由起点能力判定，过了之后
        // 由存储回答 —— 归档里的既有文件写不进去，回 -EROFS。
        report("归档里的既有文件 O_WRONLY = -EROFS(-30)", w4 == -30, w4);
        const i64 w5 = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                                 reinterpret_cast<u64>("/bin/nf"), 0x40 | 1, 0o644);
        // "没有 Create 回 -EACCES"这一格由 check_write_beyond_root 的收窄 dirfd 承担；
        // 这里守的是另一条：归档目录里不能新增名字（明写在 openat_create 里）。
        report("归档目录里新建 = -EROFS(-30)", w5 == -30, w5);
        const i64 w3 = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                                 reinterpret_cast<u64>("/hello.txt"), 0x200 /*O_TRUNC*/, 0);
        report("openat(O_TRUNC) == -EROFS", w3 == -30, w3);
    }

    // ---- ㉔ F6（t8）：范围外 applet 的退出码不能当判据（@see docs/v1/子代理-t10-修复说明.md §F6）----
    {
        // `rm -rf`（带 -f，不走交互提示）会真的去调 unlinkat(35)，所以它必须失败（退出码非 0）。
        const i64 rf = run_busybox_applet("rm", "-rf", "/bin");
        report("busybox rm -rf /bin 非 0 退出（unlinkat 范围外 ⇒ 真失败）",
               rf != 0, rf);
        // 而"东西真的还在"才是能抓到的判据（退出码可能被 applet 自己的提示吃掉）。
        const i64 still = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                                    reinterpret_cast<u64>("/bin/echo"), 0, 0);
        report("rm -rf 之后 /bin/echo 仍然打得开（只读 fs 未被删）", still >= 3, still);
        if (still >= 3) { (void)usr::sys1(usr::Nr_close, static_cast<u64>(still)); }
        // 反例留档：`rm -r`（无 -f）会先撞 faccessat(48)=ENOSYS，然后在交互提示上读到
// EOF（默认 "no"），于是 exit 0 —— 只看退出码的门禁会假通过，这一行就是证据。
        const i64 r = run_busybox_applet("rm", "-r", "/bin");
        es("b3: INFO busybox rm -r /bin（无 -f）的退出码 = ");
        en(r);
        es("  ← 只看退出码会**假通过**（见 docs/v1/子代理-t10-修复说明.md §F6）\n");
        const i64 still2 = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                                     reinterpret_cast<u64>("/bin/echo"), 0, 0);
        report("rm -r 之后 /bin/echo 仍然打得开（这才是能抓到的判据）", still2 >= 3, still2);
        if (still2 >= 3) { (void)usr::sys1(usr::Nr_close, static_cast<u64>(still2)); }
    }

    // ---- ㉕ F8（t8）：`busybox sleep 1` 必须真的睡（墙钟判据，@see docs/v1/子代理-t8-独立验证.md）----
// 判据要减去一次 exec 的固有开销：在 QEMU/TCG 上装载 1 MiB 的 busybox + musl 起动本身
// 就要若干秒墙上时间，所以只量"sleep 前后"会把 exec 的耗时也算成"睡过了"。
// 做法：先量一次同构的 applet（`uname -m`，不睡）当基线，再量 `sleep 1`，比差值 ——
// 差 >= 1 秒才算真的睡了（退出码那一半单独判，不看它也会漏掉"假成功"）。
    {
        u8 a0[16] = {};
        u8 a1[16] = {};
        (void)usr::sys2(usr::Nr_clock_gettime, 1, reinterpret_cast<u64>(a0));
        (void)run_busybox_applet("uname", "-m", 0);
        (void)usr::sys2(usr::Nr_clock_gettime, 1, reinterpret_cast<u64>(a1));
        i64 exec_sec = static_cast<i64>(rd64(a1)) - static_cast<i64>(rd64(a0));
        // 基线量两次取【较小】值：TCG 下同一次 applet 起动本身就会抖（实测 1~3 秒），
        // 取较大的那次会把"真的睡了"算成"没睡够" —— 这条判据曾经因此假红过一次。
        (void)usr::sys2(usr::Nr_clock_gettime, 1, reinterpret_cast<u64>(a0));
        (void)run_busybox_applet("uname", "-m", 0);
        (void)usr::sys2(usr::Nr_clock_gettime, 1, reinterpret_cast<u64>(a1));
        const i64 exec_sec2 = static_cast<i64>(rd64(a1)) - static_cast<i64>(rd64(a0));
        if (exec_sec2 < exec_sec) { exec_sec = exec_sec2; }

        u8 t0[16] = {};
        u8 t1[16] = {};
        (void)usr::sys2(usr::Nr_clock_gettime, 1 /*MONOTONIC*/, reinterpret_cast<u64>(t0));
        const i64 rc = run_busybox_applet("sleep", "1", 0);
        (void)usr::sys2(usr::Nr_clock_gettime, 1, reinterpret_cast<u64>(t1));
        const i64 el = static_cast<i64>(rd64(t1)) - static_cast<i64>(rd64(t0));
        es("b3: INFO 一次 applet exec 的固有墙钟秒数（两次取小）= "); en(exec_sec);
        es("；sleep 1 全程 = "); en(el); es("\n");
        report("busybox sleep 1 比同构 exec 多花 >=1 秒（墙钟，不看退出码）",
               el - exec_sec >= 1, el - exec_sec);
        report("busybox sleep 1 退出码为 0（实现后不再是假成功）", rc == 0, rc);
    }

    // ---- ⑫ exit_group：在子进程里走一次（单线程下与 exit 同义），退出码 42 要穿过 wait 收尸传回 ----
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

    // ---- H1：F_DUPFD_CLOEXEC（busybox 的 shell 保存 fd 时用它）----
    {
        const i64 d1030 = usr::sys3(usr::Nr_fcntl, 1, 1030 /*F_DUPFD_CLOEXEC*/, 10);
        report("H1-fcntl F_DUPFD_CLOEXEC 返回 >=10 的 fd", d1030 >= 10, d1030);
        const i64 g1 = (d1030 >= 3) ? usr::sys3(usr::Nr_fcntl, static_cast<u64>(d1030), 1, 0) : -1;
        report("H1-F_DUPFD_CLOEXEC 的新 fd 带 FD_CLOEXEC", g1 == 1, g1);
        const i64 d0 = usr::sys3(usr::Nr_fcntl, 1, 0 /*F_DUPFD*/, 14);
        const i64 g0 = (d0 >= 3) ? usr::sys3(usr::Nr_fcntl, static_cast<u64>(d0), 1, 0) : -1;
        report("H1-F_DUPFD 的新 fd 不带 FD_CLOEXEC（对照）", g0 == 0, g0);
        // 未实现的 fcntl 命令必须回 -EINVAL，并在内核日志里留一行（fcntl: …）便于定位。
        const i64 bad = usr::sys3(usr::Nr_fcntl, 1, 0x7ff, 0);
        report("H1-未实现的 fcntl 命令回 EINVAL", bad == -22, bad);
        if (d1030 >= 3) { (void)usr::sys1(usr::Nr_close, static_cast<u64>(d1030)); }
        if (d0 >= 3) { (void)usr::sys1(usr::Nr_close, static_cast<u64>(d0)); }
    }

    // ---- H1 的验收：嵌套 shell 的 `2>&1` 也要真的工作（外层 sh 把 fd 交给内层 sh）----
    {
        static char c1[512] = { ' ' };
        const u64 n1 = capture_sh("ls /nosuchfile 2>&1", c1, sizeof(c1));
        report("H1-单层 2>&1 送进管道", n1 >= 1, static_cast<i64>(n1));
        static char c2[512] = { ' ' };
        const u64 n2 = capture_sh("busybox sh -c \"ls /nosuchfile 2>&1\"", c2, sizeof(c2));
        report("H1-嵌套 2>&1 送进管道", n2 >= 1, static_cast<i64>(n2));
        // 对照要用落点确定的写法：busybox 的 `ls` 出错信息会落进 stdout，
// 拿它当"没有 2>&1 就该为空"的对照是错的（上一轮复核就踩了这个）。
// `echo ERR 1>&2` 由 shell 自己把 fd 1 接到 fd 2 上，落点是确定的。
        static char c3[512] = { ' ' };
        const u64 n3 = capture_sh("busybox sh -c \"echo ERR 1>&2\"", c3, sizeof(c3));
        report("H1-嵌套对照（显式 stderr，无 2>&1）管道为空", n3 == 0, static_cast<i64>(n3));
        static char c4[512] = { ' ' };
        const u64 n4 = capture_sh("busybox sh -c \"echo ERR 1>&2\" 2>&1", c4, sizeof(c4));
        report("H1-嵌套 2>&1 把显式 stderr 改道进管道", n4 > 0, static_cast<i64>(n4));
        es("b3: INFO 管道字节数：单层 = "); en(static_cast<i64>(n1));
        es("，嵌套 = "); en(static_cast<i64>(n2));
        es("，嵌套对照 = "); en(static_cast<i64>(n3)); es("\n");
    }

    // ---- ㉖ t13/G5：`FD_CLOEXEC` 必须在 `execve` 时兑现（@see docs/v1/子代理-t13-修复说明.md）----
// 判据由被 `execve` 出来的新映像（`/bin/cloexec`）给出：它查 fd 9 必须已经没了。
    {
        const i64 fd = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                                 reinterpret_cast<u64>("/hello.txt"), 0, 0);
        const i64 d9 = usr::sys3(usr::Nr_dup3, static_cast<u64>(fd), 9, 0x8'0000ull /*O_CLOEXEC*/);
        const i64 kid = usr::sys0(usr::Nr_clone);
        if (kid == 0) {
            static char c0[] = "cloexec";
            static char* cav[2] = { c0, nullptr };
            (void)usr::sys4(usr::Nr_execve, reinterpret_cast<u64>("/bin/cloexec"),
                            reinterpret_cast<u64>(cav), 0, 0);
            (void)usr::sys1(usr::Nr_exit_group, 253);
            for (;;) { }
        }
        u64 st = 0;
        (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid), reinterpret_cast<u64>(&st), 0, 0);
        report("FD_CLOEXEC 在 execve 时兑现（/bin/cloexec 以 0 退出）",
               d9 == 9 && ((st >> 8) & 0xFF) == 0, static_cast<i64>((st >> 8) & 0xFF));
        if (fd >= 3) { (void)usr::sys1(usr::Nr_close, static_cast<u64>(fd)); }
    }
// 最后按 g_fail 决定退出码：只要有一条判据失败就非 0 —— `make test` 的 grep 与退出码都会红。
    check_cap_rights();
    check_path_toolong();
    check_utimens_paths();
    check_open_access_mode();
    check_cap_rights_channel();
    check_readonly_read();
    check_cap_enforcement();
    check_recvmsg_rights();
    check_cap_rights_dir();
    check_dir_read_right();
    check_dir_lookup_traversal();
    check_fstatat_paths();
    check_generic_narrowing_keeps_ops();
    check_scm_rights_transfer();
    check_scm_ctrl_page_edge();
    check_scm_fail_no_cap_leak();
    check_recvmsg_badptr_no_loss();
    check_recvmsg_fd_full_no_loss();
    check_ipc_byte_count();
    check_align_overflow();
    check_lookup_required_for_write();
    check_recvmsg_iov_len();
    check_socketpair_no_leak_on_emfile();
    check_fork_inherits_ofd_offset();
    check_scm_console_fd_rejected();
    check_openat_notdir();
    check_unlinkat_removedir();
    check_emfile_shape();
    check_archive_mtime();
    check_write_beyond_root();
    es(g_fail == 0 ? "b3: 全部系统调用语义判据通过\n"
                               : "b3: 有判据失败\n");
    (void)usr::sys1(usr::Nr_exit, g_fail == 0 ? 0 : 1);
    for (;;) { }
}
