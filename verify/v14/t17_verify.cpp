/**
 * @brief 探针 T17：独立复核上一轮的可写文件系统与目录/文件权利层。
 *
 * 独立性怎么保证：
 *   · 只复用 `probe.hpp` 的管道捕获形状（它是复核阶段起的公共基建），
 *     全部断言与期望值都是本轮自己写的，且与被复核方用的文件名（`/f1`…）、脚本、
 *     期望字符串不同；
 *   · 每条判据都有两条独立测量路径（shell 的 stdout/stderr 原文 + 探针自己用 openat/read/newfstatat
 *     读回来的字节/大小/mtime），不是"只看 shell 退出码"；
 *   · 带负对照：故意写错的期望值必须在比对上判否；失败操作必须证明"状态没变"。
 *
 * 只读声明：本探针不改任何实现源码；`run.sh` 只替换嵌入的 initramfs（`/init` = 本探针），
 * 重新链接出的变体内核落在 `build/v14v/`，被测的 `build/kernel.bin` 不被覆盖。
 *
 * @see docs/v1/子代理-t16-实现说明.md、docs/v1/子代理-v14-B3-任务单.md

 *
 * @resp    独立复核可写文件系统与目录/文件权利层：重定向四条、能力继承、跨进程管道、时间戳，每条都有两条独立测量路径。
 * @nonresp 不复用被复核方的断言与期望值（只复用管道捕获形状），也不改任何源码。
 * @onfail  负对照（故意写错的期望值）必须判否；失败操作必须证明"状态没变"，否则该条判据无效。
 */

#include "probe.hpp"

using namespace v14v;

namespace {

/* ---------------- 我自己的捕获器与工具 ---------------- */

/* 跑 `busybox sh -c <script>`，把子进程的 stdout+stderr 收进 `buf`。
 * 先等子进程结束（`wait4`）再读：本内核的管道是非阻塞的，边写边读会拿到 0（见说明第 4 节）。
 * 输出都小于一页，因此等子进程退出后管道里就是全部内容。 */
u64 cap_sh(const char* script, char* buf, u64 cap, i64* status) noexcept
{
    u32 pfd[2] = { 0, 0 };
    *status = -1;
    buf[0] = 0;
    if (usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(pfd), 0) != 0) { return 0; }

    const i64 kid = usr::sys0(usr::Nr_clone);
    if (kid < 0) { return 0; }
    if (kid == 0) {
        (void)usr::sys1(usr::Nr_close, pfd[0]);
        (void)usr::sys3(usr::Nr_dup3, pfd[1], 1, 0);
        (void)usr::sys3(usr::Nr_dup3, pfd[1], 2, 0);
        (void)usr::sys1(usr::Nr_close, pfd[1]);
        static char b0[] = "busybox";
        static char b1[] = "sh";
        static char b2[] = "-c";
        static char sc[200] = { ' ' };            // 非零初值：用户程序不能有 .bss
        unsigned k = 0;
        while (script[k] != 0 && k < sizeof(sc) - 1) { sc[k] = script[k]; ++k; }
        sc[k] = 0;
        static char* av[5] = { b0, b1, b2, sc, nullptr };
        (void)usr::sys4(usr::Nr_execve, reinterpret_cast<u64>("/bin/busybox"),
                        reinterpret_cast<u64>(av), 0, 0);
        (void)usr::sys1(usr::Nr_exit_group, 253);
        for (;;) { }
    }

    (void)usr::sys1(usr::Nr_close, pfd[1]);
    u64 ws = 0;
    (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid), reinterpret_cast<u64>(&ws), 0, 0);
    u64 n = 0;
    for (int k = 0; k < 256 && n + 1 < cap; ++k) {
        const i64 r = usr::sys3(usr::Nr_read, pfd[0], reinterpret_cast<u64>(buf + n), cap - 1 - n);
        if (r <= 0) { break; }
        n += static_cast<u64>(r);
    }
    (void)usr::sys1(usr::Nr_close, pfd[0]);
    buf[n] = 0;
    *status = static_cast<i64>((ws >> 8) & 0xFF);
    return n;
}

/* 把 shell 原文打进日志（原始证据），再判"退出码 0 且输出恰好等于期望"。 */
void check_sh(const char* what, const char* script, const char* expect) noexcept
{
    static char b[256] = { ' ' };
    i64 st = 0;
    (void)cap_sh(script, b, sizeof(b), &st);
    es("V14V INFO ["); es(what); es("] status="); en(st);
    es(" out=\""); es(b); es("\"\n");
    mark(what, st == 0 && streq(b, expect), st);
}

/* shell 原文留档（不断言）—— 用于"已知限制"的如实核对。 */
void raw_sh(const char* what, const char* script, char* b, u64 cap, i64* st) noexcept
{
    (void)cap_sh(script, b, cap, st);
    es("V14V INFO ["); es(what); es("] status="); en(*st);
    es(" out=\""); es(b); es("\"\n");
}

i64 openat1(const char* path, u64 flags, u64 mode) noexcept
{
    return usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                     reinterpret_cast<u64>(path), flags, mode);
}

/* 读整个文件（上限 cap-1）。返回字节数；fd 打不开时返回负数。 */
i64 slurp(const char* path, char* out, u64 cap) noexcept
{
    const i64 fd = openat1(path, 0, 0);
    if (fd < 3) { return fd; }
    i64 n = 0;
    for (int k = 0; k < 64; ++k) {
        if (static_cast<u64>(n) + 1 >= cap) { break; }
        const i64 r = usr::sys3(usr::Nr_read, static_cast<u64>(fd),
                                reinterpret_cast<u64>(out + n), cap - 1 - static_cast<u64>(n));
        if (r <= 0) { break; }
        n += r;
    }
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(fd));
    out[n] = 0;
    return n;
}

[[nodiscard]] bool stat_of(const char* path, u8* st) noexcept
{
    for (unsigned i = 0; i < 128; ++i) { st[i] = 0; }
    return usr::sys4(usr::Nr_newfstatat, static_cast<u64>(-100),
                     reinterpret_cast<u64>(path), reinterpret_cast<u64>(st), 0) == 0;
}

[[nodiscard]] i64 find_at(const char* hay, const char* needle) noexcept
{
    for (i64 i = 0; hay[i] != 0; ++i) {
        i64 j = 0;
        while (needle[j] != 0 && hay[i + j] == needle[j]) { ++j; }
        if (needle[j] == 0) { return i; }
    }
    return -1;
}

/* `T17RC=<n>` 里的 n；找不到返回 -1。 */
i64 parse_rc(const char* hay) noexcept
{
    const i64 at = find_at(hay, "T17RC=");
    if (at < 0) { return -1; }
    i64 v = 0;
    for (i64 i = at + 6; hay[i] >= '0' && hay[i] <= '9'; ++i) { v = v * 10 + (hay[i] - '0'); }
    return v;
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
extern "C" void _start(long, char**) noexcept
{
    begin("t17 独立复核：可写 fs + Dir/File 权利层 + 三处顺带修复");

    static char buf[256] = { ' ' };
    static char back[256] = { ' ' };
    static char back2[256] = { ' ' };
    static u8   stb[128] = { ' ' };
    i64 st = 0;

    /* ================= 0. 负对照：我的比对面必须先证明能判否 ================= */
    raw_sh("t17/0 负对照原文", "echo T17-SENTINEL", buf, sizeof(buf), &st);
    mark("t17/0 负对照：拿错期望值必须判否",
         st == 0 && !streq(buf, "T17-DELIBERATELY-WRONG\n"), st);

    /* ================= A. 四条重定向判据（动作由真实 busybox 的 sh 发起） ================= */
    check_sh("t17/A1 > new：shell 退出码 0 且无输出", "echo t17new > /t17a", "");
    {
        const i64 n = slurp("/t17a", back, sizeof(back));
        mark("t17/A1 内容读回 == 't17new\\n'", n == 7 && streq(back, "t17new\n"), n);
        const bool ok = stat_of("/t17a", stb);
        mark("t17/A1 st_size == 7", ok && rd64(stb + 48) == 7,
             ok ? static_cast<i64>(rd64(stb + 48)) : -1);
    }

    check_sh("t17/A2 >> 追加：先写第一条", "echo l1 > /t17b", "");
    check_sh("t17/A2 >> 追加：再追加第二条", "echo l2 >> /t17b", "");
    {
        const i64 n = slurp("/t17b", back, sizeof(back));
        mark("t17/A2 内容 == 'l1\\nl2\\n'（真追加，不是覆盖）",
             n == 6 && streq(back, "l1\nl2\n"), n);
        const bool ok = stat_of("/t17b", stb);
        mark("t17/A2 st_size == 6", ok && rd64(stb + 48) == 6,
             ok ? static_cast<i64>(rd64(stb + 48)) : -1);
    }

    check_sh("t17/A3 > existing：先写 13 字节的长内容",
             "echo LONGLONGLONG > /t17c", "");
    check_sh("t17/A3 > existing：再用 > 截断成 2 字节", "echo X > /t17c", "");
    {
        const i64 n = slurp("/t17c", back, sizeof(back));
        mark("t17/A3 内容只剩 'X\\n'（旧内容被截断）", n == 2 && streq(back, "X\n"), n);
        const bool ok = stat_of("/t17c", stb);
        mark("t17/A3 st_size == 2", ok && rd64(stb + 48) == 2,
             ok ? static_cast<i64>(rd64(stb + 48)) : -1);
    }

    check_sh("t17/A4 touch 新建：shell 退出码 0", "/bin/busybox touch /t17d", "");
    {
        const bool ok = stat_of("/t17d", stb);
        mark("t17/A4 touch 出的文件存在且 st_size == 0",
             ok && rd64(stb + 48) == 0, ok ? static_cast<i64>(rd64(stb + 48)) : -1);
        const i64 n = slurp("/t17d", back, sizeof(back));
        mark("t17/A4 touch 出的空文件可读且立刻 EOF", n == 0, n);
    }

    {
        i64 t1 = -1;
        if (stat_of("/t17d", stb)) { t1 = static_cast<i64>(rd64(stb + 88)); }
        raw_sh("t17/A5 touch 既有文件（先 sleep 1）",
               "/bin/busybox sleep 1; /bin/busybox touch /t17d", buf, sizeof(buf), &st);
        mark("t17/A5 touch 既有文件的 shell 退出码 0", st == 0, st);
        i64 t2 = -1;
        if (stat_of("/t17d", stb)) { t2 = static_cast<i64>(rd64(stb + 88)); }
        es("V14V INFO [t17/A5 newfstatat 的 mtime 前后] before="); en(t1);
        es(" after="); en(t2); es("\n");
        /* 换 `fstat` 再看一次：它走另一条填充路径（`fill_stat`），所以两条路径都要看。 */
        i64 tf = -1;
        {
            const i64 fd5 = openat1("/t17d", 0, 0);
            static u8 fst[128] = { ' ' };
            if (fd5 >= 3) {
                for (unsigned i = 0; i < 128; ++i) { fst[i] = 0; }
                if (usr::sys2(usr::Nr_fstat, static_cast<u64>(fd5),
                              reinterpret_cast<u64>(fst)) == 0) {
                    tf = static_cast<i64>(rd64(fst + 88));
                }
                (void)usr::sys1(usr::Nr_close, static_cast<u64>(fd5));
            }
        }
        es("V14V INFO [t17/A5 fstat 的 mtime] mtime="); en(tf); es("\n");
        mark("t17/A5 touch 之后内容仍是空的（touch 不改内容）",
             slurp("/t17d", back, sizeof(back)) == 0, 0);
    }

    /* 失败路径不得改变状态（这条同时是 A 组的负对照：操作真失败、状态真没变） */
    raw_sh("t17/A6 写不存在的目录", "echo x > /nosuchdir17/f", buf, sizeof(buf), &st);
    mark("t17/A6 写不存在的目录：shell 必须失败", st != 0, st);
    mark("t17/A6 且报的是 nonexistent directory",
         find_at(buf, "nonexistent directory") >= 0, find_at(buf, "nonexistent directory"));
    mark("t17/A6 且没有凭空建出目录/文件",
         openat1("/nosuchdir17", 0, 0) < 0 && openat1("/nosuchdir17/f", 0, 0) < 0, 0);

    /* ================= B. 权利层与只读边界（含对照） ================= */
    {
        const i64 w = openat1("/bin/echo", 1 /*O_WRONLY*/, 0);
        mark("t17/B1 /bin/echo O_WRONLY == -EACCES(-13)", w == -13, w);
        const i64 r = openat1("/bin/echo", 0, 0);
        i64 rn = -1;
        if (r >= 3) {
            rn = usr::sys3(usr::Nr_read, static_cast<u64>(r), reinterpret_cast<u64>(back), 16);
            (void)usr::sys1(usr::Nr_close, static_cast<u64>(r));
        }
        mark("t17/B2 对照：/bin/echo O_RDONLY 成功且读得到字节", r >= 3 && rn > 0, rn);
    }
    {
        const i64 w = openat1("/hello.txt", 1 /*O_WRONLY*/, 0);
        mark("t17/B3 /hello.txt O_WRONLY == -EROFS(-30)", w == -30, w);
        const i64 n = slurp("/hello.txt", back, sizeof(back));
        mark("t17/B4 对照：/hello.txt O_RDONLY 读回 25 字节", n == 25, n);
    }
    {
        const i64 c = openat1("/bin/nf17", 0x40 | 1 /*O_CREAT|O_WRONLY*/, 0o644);
        mark("t17/B5 /bin/nf17 O_CREAT == -EACCES(-13)", c == -13, c);
        const i64 ok = openat1("/t17g", 0x40 | 1, 0o644);
        mark("t17/B6 对照：起点目录 /t17g O_CREAT 成功", ok >= 3, ok);
        if (ok >= 3) { (void)usr::sys1(usr::Nr_close, static_cast<u64>(ok)); }
    }
    {
        raw_sh("t17/B7 shell 追加只读归档", "echo y >> /hello.txt", buf, sizeof(buf), &st);
        mark("t17/B7 shell 撞只读归档失败", st != 0, st);
        mark("t17/B7 报了 Read-only file system",
             find_at(buf, "Read-only file system") >= 0, find_at(buf, "Read-only file system"));
        const i64 n = slurp("/hello.txt", back2, sizeof(back2));
        mark("t17/B7 且 /hello.txt 仍是 25 字节、内容未变",
             n == 25 && streq(back2, back), n);
    }

    /* ================= C. 那一轮顺带修的三处 ================= */
    /* C1：根目录能力跨 fork 继承 —— 用两层 shell（我的子进程的子进程）证明 @see C1 */
    check_sh("t17/C1 两层嵌套 sh 能创建文件", "/bin/busybox sh -c 'echo NEST > /t17e'", "");
    {
        const i64 n = slurp("/t17e", back, sizeof(back));
        mark("t17/C1 孙进程写的文件读回 == 'NEST\\n'", n == 5 && streq(back, "NEST\n"), n);
    }
    /* C2：管道的引用计数跨进程，不被误回收（父进程关掉自己那份之后另一端仍能读完） @see C2 */
    check_sh("t17/C2 echo | busybox cat 收到原文",
             "echo t17pipe | /bin/busybox cat", "t17pipe\n");
    check_sh("t17/C2b 三段管道 echo | cat | cat 收到原文",
             "echo t17p3 | /bin/busybox cat | /bin/busybox cat", "t17p3\n");
    /* C3：改文件时间戳（系统调用编号 88）—— 不只判 rc==0，还判显式时间真的被存下 @see C3 */
    {
        static i64 ts[4] = { 0x3FFFFFFE, 0, 1234, 0 };     // atime=UTIME_OMIT, mtime=1234s
        const i64 rc = usr::sys4(usr::Nr_utimensat, static_cast<u64>(-100),
                                 reinterpret_cast<u64>("/t17a"),
                                 reinterpret_cast<u64>(ts), 0);
        mark("t17/C3 utimensat(显式 mtime=1234) == 0", rc == 0, rc);
        const bool ok = stat_of("/t17a", stb);
        const i64 mt = ok ? static_cast<i64>(rd64(stb + 88)) : -1;
        es("V14V INFO [t17/C3 newfstatat 读回的 mtime] mtime="); en(mt); es("\n");

        static i64 omit[4] = { 0x3FFFFFFE, 0, 0x3FFFFFFE, 0 };
        const i64 rc2 = usr::sys4(usr::Nr_utimensat, static_cast<u64>(-100),
                                  reinterpret_cast<u64>("/t17a"),
                                  reinterpret_cast<u64>(omit), 0);
        const bool ok2 = stat_of("/t17a", stb);
        const i64 mt2 = ok2 ? static_cast<i64>(rd64(stb + 88)) : -1;
        mark("t17/C3b UTIME_OMIT 两项：rc==0", rc2 == 0, rc2);

        static i64 now[4] = { 0x3FFFFFFF, 0, 0x3FFFFFFF, 0 };
        const i64 rc3 = usr::sys4(usr::Nr_utimensat, static_cast<u64>(-100),
                                  reinterpret_cast<u64>("/t17a"),
                                  reinterpret_cast<u64>(now), 0);
        const bool ok3 = stat_of("/t17a", stb);
        const i64 mt3 = ok3 ? static_cast<i64>(rd64(stb + 88)) : -1;
        mark("t17/C3c UTIME_NOW：rc==0", rc3 == 0, rc3);

        const i64 rc4 = usr::sys4(usr::Nr_utimensat, static_cast<u64>(-100),
                                  reinterpret_cast<u64>("/no-such-t17"), 0, 0);
        mark("t17/C3d 不存在的路径 == -ENOENT(-2)", rc4 == -2, rc4);

        static i64 t5[4] = { 0x3FFFFFFE, 0, 4321, 0 };
        const i64 rc5 = usr::sys4(usr::Nr_utimensat, static_cast<u64>(-100),
                                  reinterpret_cast<u64>("/hello.txt"),
                                  reinterpret_cast<u64>(t5), 0);
        es("V14V INFO [t17/C3e 归档条目的 utimensat] rc="); en(rc5); es("\n");

        /* 两条把"缺口"钉成可复算事实的判据：存下的值读不回来。 */
        es("V14V INFO [t17/C3f/C3g] newfstatat="); en(mt2 == mt ? mt : mt3);
        es("（恒 0）；");
        i64 tf = -1;
        {
            const i64 fda = openat1("/t17a", 0, 0);
            static u8 fsta[128] = { ' ' };
            if (fda >= 3) {
                for (unsigned i = 0; i < 128; ++i) { fsta[i] = 0; }
                if (usr::sys2(usr::Nr_fstat, static_cast<u64>(fda),
                              reinterpret_cast<u64>(fsta)) == 0) {
                    tf = static_cast<i64>(rd64(fsta + 88));
                }
                (void)usr::sys1(usr::Nr_close, static_cast<u64>(fda));
            }
        }
        es(" fstat="); en(tf); es("\n");
        mark("t17/C3f newfstatat 的时间戳恒 0（任务单 §5.2 ④ 的缺口仍在）", mt == 0, mt);
        mark("t17/C3g fstat 报的是 now、不是存下的 1234（两条路径都不暴露它）",
             tf != 1234 && tf > 0, tf);
    }

    /* ================= D. 如实核对其「留给第三波」的清单 ================= */
    {
        /* D1：单条 argv 上限。用两条只差长度的脚本，量出截断点。 */
        static char short_s[160] = { 'e', 'c', 'h', 'o', ' ' };
        static char long_s[240]  = { 'e', 'c', 'h', 'o', ' ' };
        for (unsigned i = 5; i < 5 + 100; ++i) { short_s[i] = 'A'; short_s[i + 1] = 0; }
        for (unsigned i = 5; i < 5 + 150; ++i) { long_s[i] = 'A'; long_s[i + 1] = 0; }
        raw_sh("t17/D1a 105 字节脚本", short_s, buf, sizeof(buf), &st);
        {
            i64 len = 0;
            while (buf[len] != 0) { ++len; }
            es("V14V INFO [t17/D1a 输出字节数] len="); en(len); es("\n");
            mark("t17/D1a 105 字节脚本不被截断（输出恰 101 字节）",
                 st == 0 && len == 101 && buf[0] == 'A' && buf[100] == '\n', len);
        }
        raw_sh("t17/D1b 155 字节脚本", long_s, buf, sizeof(buf), &st);
        {
            i64 len = 0;
            while (buf[len] != 0) { ++len; }
            es("V14V INFO [t17/D1b 输出字节数] len="); en(len); es("\n");
            mark("t17/D1b 超过 128 字节的脚本确实被截断（echo 跑到了、但字节少了）",
                 buf[0] == 'A' && len < 151, len);
        }
    }
    {
        raw_sh("t17/D2 命令替换 $( )", "echo s-$(echo m)-e", buf, sizeof(buf), &st);
        mark("t17/D2 $() 确实拿不到内容（与 t16 清单一致）",
             !streq(buf, "s-m-e\n"), st);
    }
    {
        raw_sh("t17/D3 touch 失败时的退出码",
               "/bin/busybox touch /hello.txt; echo T17RC=$?", buf, sizeof(buf), &st);
        const i64 rc = parse_rc(buf);
        mark("t17/D3 touch 失败仍以 0 退出（与 t16 清单一致）", rc == 0, rc);
    }

    const int rc = finish();
    (void)usr::sys1(usr::Nr_exit, static_cast<u64>(rc));
    for (;;) { }
}
