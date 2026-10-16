/**
 * @brief 二分装置：把向量检查拆到单步，找出"哪一步 + 重定向"会复现那次崩溃。
 * 阶段 0 是对照：什么都不做，直接重定向（在探针 D 里它是干净的）。
 * 每阶段 2 次重定向；第一个出现信号死亡的阶段即触发条件，随后立刻停。
 *
 * @resp    二分装置：把向量检查拆到单步，找出"哪一步 + 重定向"会复现那次崩溃。
 * @nonresp 不在本探针里修任何东西；每阶段 2 次重定向，见到信号死亡的阶段即停。
 * @onfail  第一个出现信号死亡的阶段就是触发条件 —— 报出阶段号即可定位。
 * @see `check_vectors`（向量检查：本探针要二分定位它的哪一步触发了崩溃）
 */

#include "probe.hpp"

using namespace v14v;

namespace {

constinit int g_stop = -1;      /* 非零 则 已定位（= 0 会落 .bss，用户程序不许有 .bss） */

struct Iovec { u64 base; u64 len; };

[[nodiscard]] i64 redirect_raw() noexcept
{
    static char b0[] = "busybox";
    static char b1[] = "sh";
    static char b2[] = "-c";
    static char b3[] = "echo hi > /v14v-out || exit 5";
    static char* av[5] = { b0, b1, b2, b3, nullptr };
    const i64 kid = usr::sys0(usr::Nr_clone);
    if (kid < 0) { return -1; }
    if (kid == 0) {
        (void)usr::sys4(usr::Nr_execve, reinterpret_cast<u64>("/bin/busybox"),
                        reinterpret_cast<u64>(av), 0, 0);
        (void)usr::sys1(usr::Nr_exit_group, 253);
        for (;;) { }
    }
    u64 st = 0;
    (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid), reinterpret_cast<u64>(&st), 0, 0);
    return static_cast<i64>(st);
}

void stage(const char* name) noexcept
{
    if (g_stop != 0) { return; }
    int sig = 0;
    for (int i = 0; i < 2; ++i) {
        const i64 st = redirect_raw();
        es("V14FN "); es(name); es(" attempt="); en(i);
        es(" status="); en(st); es(" sig="); en(st < 0 ? -1 : (st & 0x7F));
        es("\n");
        if (st >= 0 && (st & 0x7F) != 0) { ++sig; }
    }
    es("V14FN "); es(name); es(" signals="); en(sig);
    es(sig == 0 ? " RESULT=clean\n" : " RESULT=crash FIRST_TRIGGER\n");
    if (sig != 0) { g_stop = 1; }
}

[[nodiscard]] i64 open_hello() noexcept
{
    return usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                     reinterpret_cast<u64>("/hello.txt"), 0, 0);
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
    (void)argc; (void)argv;
    begin("探针 FINE：把 check_vectors 拆到单步（t10 / F2）");
    g_total = 0; g_fails = 0; g_stop = 0;

    /* 0：对照 —— 什么都不做就重定向 */
    stage("stage0_nothing");

    /* 1：只 open 一个文件 */
    const i64 fd = open_hello();
    es("V14FN open fd="); en(fd); es("\n");
    stage("stage1_open");

    /* 2：readv 三个 iovec（2+3+4 = 9 字节） */
    char p[3] = {}; char q[4] = {}; char s[5] = {};
    Iovec v[3] = { { reinterpret_cast<u64>(p), 2 }, { reinterpret_cast<u64>(q), 3 },
                   { reinterpret_cast<u64>(s), 4 } };
    const i64 r3 = usr::sys3(usr::Nr_readv, static_cast<u64>(fd), reinterpret_cast<u64>(v), 3);
    es("V14FN readv3="); en(r3); es("\n");
    stage("stage2_readv3");

    /* 3：readv(iovcnt=0) */
    const i64 r0 = usr::sys3(usr::Nr_readv, static_cast<u64>(fd), reinterpret_cast<u64>(v), 0);
    es("V14FN readv0="); en(r0); es("\n");
    stage("stage3_readv0");

    /* 4：readv(iovcnt=9) 则 -EINVAL */
    const i64 r9 = usr::sys3(usr::Nr_readv, static_cast<u64>(fd), reinterpret_cast<u64>(v), 9);
    es("V14FN readv9="); en(r9); es("\n");
    stage("stage4_readv9");

    /* 5：writev 到 fd 2（两段） */
    char w1[6] = { 'w', '1', 'w', '1', 'w', '1' };
    char w2[6] = { 'w', '2', 'w', '2', 'w', '\n' };
    Iovec wv[2] = { { reinterpret_cast<u64>(w1), 6 }, { reinterpret_cast<u64>(w2), 6 } };
    const i64 w = usr::sys3(usr::Nr_writev, 2, reinterpret_cast<u64>(wv), 2);
    es("V14FN writev="); en(w); es("\n");
    stage("stage5_writev");

    /* 6：close 那个 fd */
    const i64 cl = usr::sys1(usr::Nr_close, static_cast<u64>(fd));
    es("V14FN close="); en(cl); es("\n");
    stage("stage6_close");

    if (g_stop == 0) { es("V14FN NO_TRIGGER\n"); }
    const int rc = finish();
    (void)usr::sys1(usr::Nr_exit, static_cast<u64>(rc));
    for (;;) { }
}
