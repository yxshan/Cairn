/**
 * @brief 判别实验：busybox 的错误信息到底写在哪个流上？
 *
 * 动机：此前那条对照（"嵌套但不带 2>&1"应当管道为空）在两处修复之后不再为空，
 * 于是"管道非空"这件事需要重新解释。本探针把 stdout 与 stderr 分开接到两根管道：
 *   A 管 = fd 1（stdout）、B 管 = fd 2（stderr）
 * 然后分别跑三种命令，看字节落在哪根管子里 —— 这就是"哪条流"的直接测量。
 *
 * 判据（都可失败）：
 *   1.  已知 stderr 的对照 `sh -c 'echo ERR 1>&2'` 必须落在 B 管（否则本实验的接线本身有问题）；
 *   2.  `ls /nosuchfile` 的落点由实验给出（记录事实，不作断言）。
 * ⚠️ 用户程序不能有 .bss。
 *
 * @resp    把 fd 1 与 fd 2 分开接到两根管道，直接测 busybox 的错误信息落在哪条流上。
 * @nonresp 不作断言的那一格（`ls /nosuchfile` 的落点）只记录事实。
 * @onfail  已知走 stderr 的对照若落错管子，说明本实验的接线本身有问题，必须先修接线。
 */

#include "probe.hpp"

using namespace v14v;

namespace {

struct Both {
    i64 a = 0;                 // stdout 管里的字节数
    i64 b = 0;                 // stderr 管里的字节数
};

/* 跑 `busybox sh -c <脚本>`：stdout 接到 A 管、stderr 接到 B 管，返回两根管子各收到多少字节。 */
[[nodiscard]] Both run_split(const char* script) noexcept
{
    Both out{};
    u32 pa[2] = { 0, 0 };
    u32 pb[2] = { 0, 0 };
    if (usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(pa), 0) != 0) { return out; }
    if (usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(pb), 0) != 0) { return out; }

    const i64 kid = usr::sys0(usr::Nr_clone);
    if (kid < 0) { return out; }
    if (kid == 0) {
        (void)usr::sys3(usr::Nr_dup3, static_cast<u64>(pa[1]), 1, 0);   // stdout -> A
        (void)usr::sys3(usr::Nr_dup3, static_cast<u64>(pb[1]), 2, 0);   // stderr -> B
        (void)usr::sys1(usr::Nr_close, static_cast<u64>(pa[0]));
        (void)usr::sys1(usr::Nr_close, static_cast<u64>(pb[0]));
        static char b0[] = "busybox";
        static char b1[] = "sh";
        static char b2[] = "-c";
        static char sc[160] = { ' ' };
        unsigned k = 0;
        while (script[k] != 0 && k < sizeof(sc) - 1) { sc[k] = script[k]; ++k; }
        sc[k] = 0;
        static char* av[5] = { b0, b1, b2, sc, nullptr };
        (void)usr::sys4(usr::Nr_execve, reinterpret_cast<u64>("/bin/busybox"),
                        reinterpret_cast<u64>(av), 0, 0);
        (void)usr::sys1(usr::Nr_exit_group, 253);
        for (;;) { }
    }
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(pa[1]));
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(pb[1]));
    u64 ws = 0;
    (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid), reinterpret_cast<u64>(&ws), 0, 0);
    u8 tmp[64] = {};
    for (int round = 0; round < 8; ++round) {
        const i64 x = usr::sys3(usr::Nr_read, static_cast<u64>(pa[0]),
                                reinterpret_cast<u64>(tmp), sizeof(tmp));
        if (x > 0) { out.a += x; } else { break; }
    }
    for (int round = 0; round < 8; ++round) {
        const i64 x = usr::sys3(usr::Nr_read, static_cast<u64>(pb[0]),
                                reinterpret_cast<u64>(tmp), sizeof(tmp));
        if (x > 0) { out.b += x; } else { break; }
    }
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(pa[0]));
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(pb[0]));
    return out;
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
    begin("探针 T15-STREAMS：错误信息落在哪条流上（stdout / stderr 分开接管道）");

    const Both ctl = run_split("echo ERR 1>&2");                 // 已知写 stderr
    es("V14V INFO `echo ERR 1>&2`：stdout 管 = "); en(ctl.a);
    es(" 字节，stderr 管 = "); en(ctl.b); es(" 字节\n");
    mark("对照：显式写 stderr 的命令落在 stderr 管（接线正确）", ctl.b > 0 && ctl.a == 0, ctl.b);

    const Both ls = run_split("ls /nosuchfile");
    es("V14V INFO `ls /nosuchfile`：stdout 管 = "); en(ls.a);
    es(" 字节，stderr 管 = "); en(ls.b); es(" 字节\n");
    mark("记录：busybox 的 ls 出错信息落在 stdout 管", ls.a > 0, ls.a);

    const Both red = run_split("echo ERR 1>&2 2>&1");
    es("V14V INFO `echo ERR 1>&2 2>&1`：stdout 管 = "); en(red.a);
    es("，stderr 管 = "); en(red.b); es("\n");

    const int rc = finish();
    (void)usr::sys1(usr::Nr_exit, static_cast<u64>(rc));
    for (;;) { }
}
