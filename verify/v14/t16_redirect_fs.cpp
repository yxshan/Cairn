/**
 * @brief 探针 T16：可写文件系统与 Dir/File 权利层，判据全部经真实 busybox 的 shell。
 *
 * 为什么必须经 shell 而不是自写程序：`>`、`>>`、`touch` 这一组是 shell 自己的语法，
 * shell 用 `open(path, O_WRONLY|O_CREAT|O_TRUNC|O_APPEND)` 实现它们。自写程序可以
 * 直接调 `openat` 绕过 shell 的实际调用形状，那样证明不了 `sh` 可用。
 *
 * 捕获方式沿用 T13 的管道写法：父进程建管道，子进程把 fd 1 与 fd 2 都接到管道写端
 * 再 exec `busybox sh -c <脚本>`，于是脚本里所有命令的 stdout 与 stderr 都进管道，
 * 父进程按整段原文比对。判据因此是"这条脚本的输出必须恰好等于某个字符串"，
 * 而不是"输出里出现过某个词"。
 *
 * 两条已知限制决定了脚本的形状，都不是本层引入的：
 *   - 单条 argv 字符串上限 128 字节（`Arg_max_len`），所以每条脚本都写得很短，
 *     超过这个长度会被截断到半个单词，症状是 `sh: ec: not found` 这种怪错；
 *   - initramfs 里只有 `/bin/busybox`，没有 applet 别名的软链，所以 applet 一律
 *     写成 `busybox <applet>`（写裸 `cat` 会得到 exit 127）。
 * 这两条留给第三波的参数块与缓冲上限工作处理，本探针按现状写短脚本绕开，不改判据强度。
 *
 * 已知限制（本层）：覆盖层是内存态，重启即消失；每个文件上限 16 KiB。
 *
 * @see docs/v1/子代理-v14-B3-任务单.md

 *
 * @resp    验可写文件系统与目录/文件权利层（重定向、追加、截断、touch），全部判据经真实 busybox 的 shell。
 * @nonresp 不用自写程序绕过 shell：`>`/`>>`/`touch` 是 shell 自己的语法，自写程序证明不了 `sh` 可用。
 * @onfail  脚本里的命令只要有一条没做到，管道里的原文就对不上期望值 —— 逐格报出差异。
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

//  跑 `busybox sh -c <script>`，把它的 stdout 与 stderr 一起收进 `buf`。
// 返回字节数；`buf` 总是 NUL 结尾。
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
        static char b0[] = "busybox";
        static char b1[] = "sh";
        static char b2[] = "-c";
        static char sc[160] = { ' ' };           // 非零初值，用户程序不能有 .bss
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

/* 跑一条脚本并把捕获原文写进日志，然后判"输出恰好等于期望"。 */
void check_script(const char* what, const char* script, const char* expect,
                  char* buf, u64 cap) noexcept
{
    i64 st = 0;
    (void)capture_sh(script, buf, cap, &st);
    es("V14V INFO [");
    es(what);
    es("] st=");
    en(st);
    es(" out=\"");
    es(buf);
    es("\"\n");
    mark(what, streq(buf, expect), static_cast<i64>(find_at(buf, expect)));
}

/* 用探针自己的系统调用读文件；返回字节数，失败返回 -1。 */
[[nodiscard]] i64 read_all(const char* path, char* out, u64 cap) noexcept
{
    const i64 fd = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                             reinterpret_cast<u64>(path), 0, 0);
    if (fd < 0) { return -1; }
    const i64 n = usr::sys3(usr::Nr_read, static_cast<u64>(fd), reinterpret_cast<u64>(out), cap - 1);
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(fd));
    if (n < 0) { return -1; }
    out[n] = 0;
    return n;
}

[[nodiscard]] i64 size_of_file(const char* path) noexcept
{
    const i64 fd = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                             reinterpret_cast<u64>(path), 0, 0);
    if (fd < 0) { return -1; }
    static u8 st[128] = { 1 };                   // 非零初值，避开 .bss
    const i64 r = usr::sys2(usr::Nr_fstat, static_cast<u64>(fd), reinterpret_cast<u64>(st));
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(fd));
    if (r != 0) { return -1; }
    return static_cast<i64>(rd64(st + 48));
}

} // namespace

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
    begin("探针 T16：可写 fs 与 Dir/File 权利层（四条重定向判据经真实 busybox 的 sh）");

    static char b1[512] = { ' ' };
    static char b2[512] = { ' ' };
    static char b3[512] = { ' ' };
    static char b4[512] = { ' ' };
    static char b5[512] = { ' ' };
    static char b6[512] = { ' ' };
    static char b7[512] = { ' ' };
    static char b8[512] = { ' ' };
    static char b9[512] = { ' ' };

    /* 1.  `> new`：新文件。 */
    check_script("t16: > new 成立（新文件内容）", "echo hi-1 > /f1; busybox cat /f1", "hi-1\n",
                 b1, sizeof(b1));
    /* 2.  `>> file`：对已存在的文件追加。 */
    check_script("t16: >> 追加（既有文件不丢原内容）",
                 "echo more-2 >> /f1; busybox cat /f1", "hi-1\nmore-2\n", b2, sizeof(b2));
    /* 3.  `> existing`：截断覆盖。 */
    check_script("t16: > existing 截断（只剩新内容）",
                 "echo zz > /f1; busybox cat /f1", "zz\n", b3, sizeof(b3));
    /* 4.  `touch`：已存在文件，内容与大小都不变。 */
    check_script("t16: touch 后内容不变", "busybox touch /f1; busybox cat /f1", "zz\n",
                 b4, sizeof(b4));
    mark("t16: touch 后大小不变（仍 3 字节）", size_of_file("/f1") == 3, size_of_file("/f1"));

    /* 更深一层：同一条命令连跑两次，第二次仍是截断而不是追加。 */
    check_script("t16: 重复执行仍是截断（same 只出现一次）",
                 "echo same > /f2; echo same > /f2; busybox cat /f2", "same\n",
                 b5, sizeof(b5));
    /* 更深一层：`>` 之后再 `>>`，两种语义必须能区分。 */
    check_script("t16: > 之后再 >> 语义可区分（a 之后是 b）",
                 "echo a > /f3; echo b >> /f3; busybox cat /f3", "a\nb\n", b6, sizeof(b6));
    /* 更深一层：重定向与管道同一条命令行。 */
    check_script("t16: 管道+重定向同用（管道内容落盘）",
                 "echo piped | busybox cat > /f4; busybox cat /f4", "piped\n", b7, sizeof(b7));
    /* 同一次启动内可见：写之后立刻读，内容必须一致。 */
    check_script("t16: 写后立即读一致（同一脚本内 cat）",
                 "echo vis > /f6; busybox cat /f6", "vis\n", b8, sizeof(b8));

    //  失败路径不得改变状态（经真实 shell 触发）。
    // 前端加了 `2>&1`，所以 shell 的报错也在捕获里，能直接看到 errno 文本。
    check_script("t16: 不可创建目录时 shell 报错（不留下文件）",
                 "echo x > /nosuchdir/f 2>&1", "sh: can't create /nosuchdir/f: nonexistent directory\n",
                 b9, sizeof(b9));
    const i64 half = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                               reinterpret_cast<u64>("/nosuchdir/f"), 0, 0);
    mark("t16: 失败后没有留下半个文件（/nosuchdir/f 不存在）", half == -2, half);
    const i64 nd = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                             reinterpret_cast<u64>("/nosuchdir"), 0, 0);
    mark("t16: 失败后没有凭空建出目录（/nosuchdir 不存在）", nd == -2, nd);

    static char b10[512] = { ' ' };
    check_script("t16: 只读归档仍回 EROFS（shell 报只读文件系统）",
                 "echo y >> /hello.txt 2>&1",
                 "sh: can't create /hello.txt: Read-only file system\n", b10, sizeof(b10));

    /* 只读归档的内容与长度都没被改动。 */
    static char arch[64] = { ' ' };
    const i64 na = read_all("/hello.txt", arch, sizeof(arch));
    mark("t16: 只读归档内容未被改动",
         na == 25 && streq(arch, "hello from the initramfs\n"), na);
    /* 归档的写意图与截断意图在 open 阶段就回 EROFS，不给假的可写 fd。 */
    const i64 ew = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                             reinterpret_cast<u64>("/hello.txt"), 1, 0);
    mark("t16: 归档文件写意图在 open 阶段回 EROFS(-30)", ew == -30, ew);
    const i64 et = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                             reinterpret_cast<u64>("/hello.txt"), 0x200, 0);
    mark("t16: 归档文件截断意图也回 EROFS(-30)", et == -30, et);

    //  ---- 权利层：判据是"没有权利时必须失败"，不是"有权利时成功" ----
    // 打开 `/bin` 得到的是派生的目录能力，派生基线只给 `Lookup` 与 `Read`。
    // 于是用这个 fd 去创建、去写既有文件都应当被拒，而只读打开仍然可以。
    const i64 dfd = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                              reinterpret_cast<u64>("/bin"), 0, 0);
    mark("t16: 打开 /bin 得到目录 fd", dfd >= 3, dfd);
    if (dfd >= 3) {
        const i64 c = usr::sys4(usr::Nr_openat, static_cast<u64>(dfd),
                                reinterpret_cast<u64>("nf"), 0x40 | 1, 0o644);
        mark("t16: 无 Dir::Create 时新建回 EACCES(-13)", c == -13, c);
        const i64 w = usr::sys4(usr::Nr_openat, static_cast<u64>(dfd),
                                reinterpret_cast<u64>("echo"), 1, 0);
        mark("t16: 无 Dir::Write 时写既有文件回 EACCES(-13)", w == -13, w);
        const i64 r = usr::sys4(usr::Nr_openat, static_cast<u64>(dfd),
                                reinterpret_cast<u64>("echo"), 0, 0);
        mark("t16: 只有 Lookup 时只读打开仍然成功（对照）", r >= 3, r);
        if (r >= 3) {
            static char wb[8] = { 'x', 'y', 0, 0, 0, 0, 0, 0 };
            const i64 ww = usr::sys3(usr::Nr_write, static_cast<u64>(r),
                                     reinterpret_cast<u64>(wb), 2);
            //  按 ADR-0026 的授予规则，这个 fd 以 O_RDONLY 打开，本来就没有 Write（参见 ADR-0026）；
            //  按 POSIX「这条方向没打开」的说法回 -EBADF，与 read 对齐。
            mark("t16: 无 File::Write 时 write 回 EBADF(-9)", ww == -9, ww);
            (void)usr::sys1(usr::Nr_close, static_cast<u64>(r));
        }
        (void)usr::sys1(usr::Nr_close, static_cast<u64>(dfd));
    }

    /* ---- 容量上限：第 17 个 1 KiB 块必须失败，且大小停在 16 KiB ---- */
    const i64 f5 = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                             reinterpret_cast<u64>("/f5"), 0x40 | 0x200 | 1, 0o644);
    mark("t16: /f5 可创建并打开（O_CREAT|O_TRUNC|O_WRONLY）", f5 >= 3, f5);
    if (f5 >= 3) {
        static char blk[1024] = { 'k' };
        i64 last = 0;
        for (int i = 0; i < 17; ++i) {
            last = usr::sys3(usr::Nr_write, static_cast<u64>(f5),
                             reinterpret_cast<u64>(blk), sizeof(blk));
        }
        mark("t16: 超上限（第 17 KiB）回 EFBIG(-27)", last == -27, last);
        (void)usr::sys1(usr::Nr_close, static_cast<u64>(f5));
        const i64 sz = size_of_file("/f5");
        mark("t16: 失败写不改长度（停在 16384）", sz == 16384, sz);
    }

    /* 写过的文件也能被探针自己读回（跨进程可见性）。 */
    static char back[64] = { ' ' };
    const i64 nb = read_all("/f1", back, sizeof(back));
    mark("t16: 写过的文件能被探针自己读回（/f1 = zz）", nb == 3 && streq(back, "zz\n"), nb);

    const int rc = finish();
    (void)usr::sys1(usr::Nr_exit, static_cast<u64>(rc));
    for (;;) { }
}
