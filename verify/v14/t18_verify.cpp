/**
 * @brief 探针 T18：修完上一轮四条 findings 之后的独立复核（详见 @see 的验证报告）。
 *
 * 四件事，每件都用"两条独立路径"或"机制可观测"的方式判，而不是只看系统调用的返回值：
 *   1. 时间戳写得进、读得回：`utimensat` 写一个已知值，再用 `fstat`、`newfstatat`
 *      和 `busybox ls -l` 三条路径看同一件事（第三种是真实调用方的视图）；
 *   2. 长脚本不再被截断（单条 argv 上限提高之后，脚本末尾的标记必须出现）；
 *   3. `$( )` 真的拿到子进程的输出（要求通道读有阻塞语义）；
 *   4. `busybox touch` 的效果：先写一个旧时间戳，`touch` 之后它必须变成"现在"——
 *      这条不依赖 touch 的退出码（busybox 在这一步失败时也可能退 0）。
 *
 * 已知边界：归档条目（initramfs 里的文件）的 mtime 仍报 0，因为本内核还不解析
 * cpio 头的 mtime 字段；探针只对覆盖层（运行时新建的文件）判时间戳。
 *
 * @see docs/v1/子代理-t17-验证报告.md

 *
 * @resp    复核修完四条缺陷之后的四件事：时间戳三条路径读回一致、长脚本不被截断、命令替换拿到输出、`touch` 真的改时间。
 * @nonresp 不看系统调用的单个返回值就下结论 —— 每件都要"两条独立路径"或"机制可观测"。
 * @onfail  任一条路径与其他路径不一致即判否（例如时间戳写得进却读不回，那是假成功）。
 */

#include "probe.hpp"

using namespace v14v;

namespace {

/* 在 `hay` 里找 `needle`；没有则 -1。 */
[[nodiscard]] i64 find_at(const char* hay, const char* needle) noexcept
{
    for (i64 i = 0; hay[i] != 0; ++i) {
        i64 j = 0;
        while (needle[j] != 0 && hay[i + j] == needle[j]) { ++j; }
        if (needle[j] == 0) { return i; }
    }
    return -1;
}

/* 把两项 `timespec`（atime、mtime）按小端写进 32 字节。 */
void pack_times(u8* ts, u64 sec) noexcept
{
    for (unsigned k = 0; k < 32; ++k) { ts[k] = 0; }
    for (unsigned rep = 0; rep < 2; ++rep) {
        u64 v = sec;
        for (unsigned k = 0; k < 8; ++k) { ts[rep * 16 + k] = static_cast<u8>(v & 0xFFull); v >>= 8; }
    }
}

/* `fstat` 的 st_mtime（偏移 88）。 */
[[nodiscard]] i64 mtime_by_fstat(const char* path) noexcept
{
    const i64 fd = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                             reinterpret_cast<u64>(path), 0, 0);
    if (fd < 3) { return -1; }
    static u8 st[128] = { 1 };
    const i64 r = usr::sys2(usr::Nr_fstat, static_cast<u64>(fd), reinterpret_cast<u64>(st));
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(fd));
    return (r == 0) ? static_cast<i64>(rd64(st + 88)) : -1;
}

/* `newfstatat` 的 st_mtime。 */
[[nodiscard]] i64 mtime_by_newfstatat(const char* path) noexcept
{
    static u8 st[128] = { 1 };
    const i64 r = usr::sys4(usr::Nr_newfstatat, static_cast<u64>(-100),
                            reinterpret_cast<u64>(path), reinterpret_cast<u64>(st), 0);
    return (r == 0) ? static_cast<i64>(rd64(st + 88)) : -1;
}

/* 跑 `busybox sh -c <script>`，把 stdout 与 stderr 收进 buf。 */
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
    begin("探针 T18：utimensat 的时间戳要读得回来 / 长脚本 / 命令替换 / touch 的效果");

    /* 先建一个覆盖层文件并写内容（后面的时间戳与 touch 都针对它）。 */
    {
        static char body[8] = { 'k', '1', '\n', 0, 0, 0, 0, 0 };
        const i64 fd = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                                 reinterpret_cast<u64>("/f18"), 0x40 | 0x200 | 1, 0o644);
        if (fd >= 3) {
            (void)usr::sys3(usr::Nr_write, static_cast<u64>(fd), reinterpret_cast<u64>(body), 3);
            (void)usr::sys1(usr::Nr_close, static_cast<u64>(fd));
        }
    }

    /* ---- 1. 已知 mtime 的往返：三条路径看同一件事 ----
     * 1700000000 对应 2023-11-14 UTC，所以 `ls -l` 的日期列必须出现 2023，且不能是 1970。 */
    {
        constexpr u64 known = 1700000000ull;          // 2023-11-14
        static u8 ts[32] = { ' ' };
        pack_times(ts, known);
        const i64 set = usr::sys4(usr::Nr_utimensat, static_cast<u64>(-100),
                                  reinterpret_cast<u64>("/f18"), reinterpret_cast<u64>(ts), 0);
        const i64 m_fstat = mtime_by_fstat("/f18");
        const i64 m_nstat = mtime_by_newfstatat("/f18");

        static char cap[512] = { ' ' };
        i64 st = 0;
        (void)capture_sh("busybox ls -l /f18", cap, sizeof(cap), &st);
        es("V14V INFO busybox ls -l /f18 = \"");
        es(cap);
        es("\"\n");

        mark("t18: utimensat 回 0", set == 0, set);
        mark("t18: fstat 读回的 mtime == 已知值", m_fstat == static_cast<i64>(known), m_fstat);
        mark("t18: newfstatat 读回的 mtime == 已知值", m_nstat == static_cast<i64>(known), m_nstat);
        mark("t18: 两条路径读到的是同一个值（不是各报各的）",
             m_fstat == m_nstat && m_fstat > 0, m_fstat - m_nstat);
        mark("t18: busybox ls -l 的日期不是 1970", find_at(cap, "1970") < 0, 0);
        mark("t18: busybox ls -l 的日期是 2023（已知值的年份）",
             find_at(cap, "2023") >= 0, 0);
    }

    /* ---- 2. 长脚本：300 字节以上，末尾的标记必须出现 ---- */
    {
        static char script[512] = { ' ' };
        static const char head[] = "echo long > /f19; busybox cat /f19; ";
        static const char tail[] = "echo T18-LONG-OK";
        unsigned w = 0;
        for (unsigned k = 0; head[k] != 0 && w < sizeof(script) - 1; ++k) { script[w++] = head[k]; }
        for (unsigned r = 0; r < 60 && w < sizeof(script) - 1; ++r) {
            script[w++] = ':'; script[w++] = ' '; script[w++] = ';'; script[w++] = ' ';
        }
        for (unsigned k = 0; tail[k] != 0 && w < sizeof(script) - 1; ++k) { script[w++] = tail[k]; }
        script[w] = 0;
        es("V14V INFO 脚本长度 = "); en(static_cast<i64>(w)); es("\n");

        static char cap[512] = { ' ' };
        i64 st = 0;
        const u64 n = capture_sh(script, cap, sizeof(cap), &st);
        mark("t18: 300 字节以上的脚本跑到了最后一行（没有被截断）",
             n > 0 && find_at(cap, "T18-LONG-OK") >= 0, static_cast<i64>(n));
        mark("t18: 长脚本里前面那半句也真的执行了（内容写进 /f19）",
             find_at(cap, "long") >= 0, 0);
    }

    /* ---- 3. 命令替换 `$( )`：必须拿到子进程的输出 ---- */
    {
        static char cap[256] = { ' ' };
        i64 st = 0;
        const u64 n = capture_sh("X=$(busybox echo abc); echo GOT-$X", cap, sizeof(cap), &st);
        es("V14V INFO 命令替换输出 = \""); es(cap); es("\"\n");
        mark("t18: $( ) 取到了子进程的输出", n > 0 && find_at(cap, "GOT-abc") >= 0,
             static_cast<i64>(n));
    }

    /* ---- 4. touch 的效果（不依赖它的退出码）---- */
    {
        static u8 ts[32] = { ' ' };
        pack_times(ts, 1000000000ull);            // 2001-09-09，一个明显更早的时间
        (void)usr::sys4(usr::Nr_utimensat, static_cast<u64>(-100),
                        reinterpret_cast<u64>("/f18"), reinterpret_cast<u64>(ts), 0);
        const i64 before = mtime_by_fstat("/f18");

        /* 内核没有 RTC：`utimensat(times=NULL)` 的"现在"是开机以来的秒数，
         * 所以判据不能是"变大"，只能是"变了，并且等于现在"。 */
        static u8 clk[16] = { 1 };
        (void)usr::sys2(usr::Nr_clock_gettime, 0, reinterpret_cast<u64>(clk));
        const i64 now = static_cast<i64>(rd64(clk + 0));

        static char cap[256] = { ' ' };
        i64 st = 0;
        (void)capture_sh("busybox touch /f18", cap, sizeof(cap), &st);
        const i64 after = mtime_by_fstat("/f18");

        es("V14V INFO touch 前 mtime = "); en(before);
        es("，touch 后 = "); en(after);
        es("，内核的 now = "); en(now); es("\n");
        mark("t18: 已知的旧 mtime 确实被写下去了（前一个值 == 1000000000）",
             before == 1000000000, before);
        mark("t18: busybox touch 改变了 mtime（效果可观测，不看退出码）",
             after != before, after - before);
        mark("t18: touch 写下的就是内核的当下时间（差不超过 2 秒）",
             after >= now - 2 && after <= now + 2, after - now);
    }

    const int rc = finish();
    (void)usr::sys1(usr::Nr_exit, static_cast<u64>(rc));
    for (;;) { }
}
