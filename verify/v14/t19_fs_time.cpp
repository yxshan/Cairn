/**
 * @brief 独立复核：时间戳两条路径读回一致，且 `ls -l` 的日期不再是 1970
 * + 上一轮自查出的单位不一致（`/100` 与 `/10^7`）真的统一了。
 * ⚠️ 用户程序不能有 .bss。
 *
 * @resp    独立复核时间戳：两条读取路径读回一致，`ls -l` 的日期不再是 1970，且单位换算前后统一。
 * @nonresp 不引用被测方的自查结论。
 * @onfail  写进去读不回来（或读数与写入值不一致）就判否 —— 那是"假成功"。
 */

#include "probe.hpp"

using namespace v14v;

namespace {

inline constexpr u64 Known_mtime = 1700000000ull;   /* 2023-11-14T22:13:20Z */

void show(const char* tag, i64 v) noexcept
{
    es("V14V INFO ");
    es(tag);
    es(" = ");
    en(v);
    es("\n");
}

[[nodiscard]] u64 st_mtime(const u8* st) noexcept { return rd64(st + 88); }
[[nodiscard]] u64 st_atime_(const u8* st) noexcept { return rd64(st + 72); }
[[nodiscard]] u64 st_ctime_(const u8* st) noexcept { return rd64(st + 104); }

struct Ls_out {
    i64 bytes = 0;
    char text[160] = {};
};

/* 跑一次 `busybox ls -l <path>`，stdout 进管道，返回内容（报告走 fd 2）。 */
[[nodiscard]] Ls_out run_ls_l(const char* path) noexcept
{
    Ls_out out{};

    u32 p[2] = { 0, 0 };
    if (usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(p), 0) != 0) { return out; }
    char b0[8] = { 'b', 'u', 's', 'y', 'b', 'o', 'x', 0 };
    char b1[3] = { 'l', 's', 0 };
    char b2[3] = { '-', 'l', 0 };
    char b3[16] = {};
    unsigned k = 0;
    while (path[k] != 0 && k < 15) { b3[k] = path[k]; ++k; }
    char* av[5] = { b0, b1, b2, b3, 0 };
    const i64 kid = usr::sys0(usr::Nr_clone);
    if (kid == 0) {
        (void)usr::sys3(usr::Nr_dup3, static_cast<u64>(p[1]), 1, 0);
        (void)usr::sys4(usr::Nr_execve, reinterpret_cast<u64>("/bin/busybox"),
                        reinterpret_cast<u64>(av), 0, 0);
        (void)usr::sys1(usr::Nr_exit_group, 253);
        for (;;) { }
    }
    u64 st = 0;
    (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid), reinterpret_cast<u64>(&st), 0, 0);
    u8 buf[128] = {};
    const i64 n = usr::sys3(usr::Nr_read, static_cast<u64>(p[0]), reinterpret_cast<u64>(buf), 120);
    es("V14V INFO busybox ls -l 原始输出（");
    en(n);
    es(" 字节）：\"");
    for (i64 i = 0; i < n && i < 120; ++i) { const char c[2] = { static_cast<char>(buf[i]), 0 }; es(c); }
    es("\"\n");
    out.bytes = n;
    for (i64 i = 0; i < n && i < 150; ++i) { out.text[i] = static_cast<char>(buf[i]); }
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(p[0]));
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(p[1]));
    return out;
}

[[nodiscard]] bool has(const char* hay, const char* needle) noexcept
{
    for (unsigned i = 0; hay[i] != 0; ++i) {
        unsigned j = 0;
        while (needle[j] != 0 && hay[i + j] == needle[j]) { ++j; }
        if (needle[j] == 0) { return true; }
    }
    return false;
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
    begin("探针 T19-FS-TIME：F2 时间戳的独立复核");

    /* 1. 建一个覆盖层文件 */
    const i64 fd = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                             reinterpret_cast<u64>("/t19-mt"),
                             0x40 /*O_CREAT*/ | 1 /*O_WRONLY*/, 0o644);
    mark("建 /t19-mt（O_CREAT|O_WRONLY）", fd >= 3, fd);
    if (fd < 3) { const int r = finish(); (void)usr::sys1(usr::Nr_exit, static_cast<u64>(r)); for (;;) { } }
    (void)usr::sys3(usr::Nr_write, static_cast<u64>(fd), reinterpret_cast<u64>("x"), 1);
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(fd));

    /* 2. 写一个已知 mtime（1700000000 = 2023-11-14） */
    u64 ts[4] = { 0, 0, Known_mtime, 0 };          /* [atime, mtime]，每项 sec+nsec */
    const i64 u = usr::sys4(usr::Nr_utimensat, static_cast<u64>(-100),
                            reinterpret_cast<u64>("/t19-mt"),
                            reinterpret_cast<u64>(ts), 0);
    mark("utimensat 写已知时间戳 rc=0", u == 0, u);

    /* 3. 两条路径读回：fstat 与 newfstatat */
    u8 s1[128] = {};
    u8 s2[128] = {};
    const i64 fd2 = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                              reinterpret_cast<u64>("/t19-mt"), 0, 0);
    mark("只读打开 /t19-mt", fd2 >= 3, fd2);
    if (fd2 >= 3) {
        (void)usr::sys2(usr::Nr_fstat, static_cast<u64>(fd2), reinterpret_cast<u64>(s1));
    }
    (void)usr::sys4(usr::Nr_newfstatat, static_cast<u64>(-100),
                    reinterpret_cast<u64>("/t19-mt"), reinterpret_cast<u64>(s2), 0);
    show("fstat   的 st_mtime", static_cast<i64>(st_mtime(s1)));
    show("newfstatat 的 st_mtime", static_cast<i64>(st_mtime(s2)));
    mark("已知 mtime 经 fstat 读回 == 1700000000", st_mtime(s1) == Known_mtime,
         static_cast<i64>(st_mtime(s1)));
    mark("已知 mtime 经 newfstatat 读回 == 1700000000", st_mtime(s2) == Known_mtime,
         static_cast<i64>(st_mtime(s2)));
    mark("两条路径一致", st_mtime(s1) == st_mtime(s2), static_cast<i64>(st_mtime(s1)));
    mark("atime/mtime/ctime 都被填成同一个值（fill_stat 的三连写）",
         st_atime_(s1) == Known_mtime && st_ctime_(s1) == Known_mtime,
         static_cast<i64>(st_atime_(s1)));

    /* 4. busybox 的 ls -l 日期列（自己跑、自己看原文） */
    {
        const Ls_out lo = run_ls_l("/t19-mt");
        mark("busybox ls -l 的日期列出现 2023（1700000000 对应 2023-11-14）",
             has(lo.text, "2023"), lo.bytes);
        mark("busybox ls -l 的日期列**不再**是 1970（F2 的最小症状）",
             !has(lo.text, "1970"), lo.bytes);
    }

    /* 5. 单位一致性：把 mtime 设成"现在"（times=0），与 clock_gettime(REALTIME) 比 */
    const i64 u2 = usr::sys4(usr::Nr_utimensat, static_cast<u64>(-100),
                             reinterpret_cast<u64>("/t19-mt"), 0, 0);
    mark("utimensat(times=NULL ⇒ 现在) rc=0", u2 == 0, u2);
    u8 s3[128] = {};
    (void)usr::sys2(usr::Nr_fstat, static_cast<u64>(fd2), reinterpret_cast<u64>(s3));
    u8 now[16] = {};
    (void)usr::sys2(usr::Nr_clock_gettime, 0 /*REALTIME*/, reinterpret_cast<u64>(now));
    const u64 wall = rd64(now + 0);
    const u64 mt = st_mtime(s3);
    show("clock_gettime(REALTIME).tv_sec", static_cast<i64>(wall));
    show("utimensat(现在) 之后 fstat 的 st_mtime", static_cast<i64>(mt));
    const i64 diff = static_cast<i64>(mt) - static_cast<i64>(wall);
    show("差值（秒；若单位没统一这里会是 ~±370000）", diff);
    mark("utimensat(\"现在\") 的 mtime 与 clock_gettime 相差 <= 3 秒（单位统一了）",
         diff <= 3 && diff >= -3, diff);
    if (fd2 >= 3) { (void)usr::sys1(usr::Nr_close, static_cast<u64>(fd2)); }

    {
        const i64 kid = usr::sys0(usr::Nr_clone);
        if (kid == 0) { (void)usr::sys1(usr::Nr_exit, 0); for (;;) { } }
        u64 st = 0;
        (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid), reinterpret_cast<u64>(&st), 0, 0);
    }

    const int rc = finish();
    (void)usr::sys1(usr::Nr_exit, static_cast<u64>(rc));
    for (;;) { }
}
