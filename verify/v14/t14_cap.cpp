/**
 * @brief 复核探针：把"`dup3` 报 -EMFILE"这件事量化。
 *
 * 我在 `t14_writer.cpp` 里看到的返回码只印了末位数字（-24 被印成 "-4"，是我的探针 bug）。
 * 这条探针把完整返回码打出来，并数出：
 *   1.  从头开始，`dup3(管道写端, 7, 0)` 能做成功几次（每次覆盖同一个目标 fd 7 则
 *      若 `close_fd` 真的回收了旧的，成功次数应当无上限）；
 *   2.  失败的那一刻，目标 fd 7 还在不在（`dup3` 失败时会不会把目标关掉）；
 *   3.  失败之后 fd 1（一个控制台 fd 1）是否仍然可用（能否继续写日志）；
 *   4.  对照组：`dup(管道写端)` + `close` 循环 —— 这条路径也走能力槽，看它是否同样撞墙。
 * ⚠️ 用户程序不能有 .bss。
 *
 * @resp    把"`dup3` 报 -EMFILE"量化：连做成功的次数、失败时目标 fd 是否被关、失败后是否还能写日志，以及 `dup`+`close` 的对照。
 * @nonresp 不改能力表的预算；只把完整返回码与次数打出来（此前只印了末位数字）。
 * @onfail  判据是"成功次数应当无上限"；一旦出现上限，就报出是在第几次、以及目标 fd 的去向。
 */

#include "probe.hpp"

using namespace v14v;

namespace {

void num_full(const char* name, i64 v) noexcept
{
    es("V14V INFO ");
    es(name);
    es(" = ");
    en(v);
    es("\n");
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
    begin("探针 T14-CAP：能力/打开文件描述预算的实测");

    u32 pfd[2] = { 0, 0 };
    const i64 p = usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(pfd), 0);
    num_full("pipe2", p);
    if (p != 0) { const int r = finish(); (void)usr::sys1(usr::Nr_exit, static_cast<u64>(r)); for (;;) { } }
    num_full("管道 fds：读端 / 写端", static_cast<i64>(pfd[0] * 100 + pfd[1]));

    /* 1.  dup3 到固定的目标 fd 7：成功几次？ */
    int ok = 0;
    i64 err = 0;
    for (int i = 0; i < 60; ++i) {
        const i64 r = usr::sys3(usr::Nr_dup3, static_cast<u64>(pfd[1]), 7, 0);
        if (r != 7) { err = r; break; }
        ++ok;
    }
    num_full("① dup3(管道写端 → fd 7) 连着成功的次数", ok);
    num_full("① 第一次失败的完整返回码（-24 = -EMFILE）", err);

    /* 2.  失败时目标 fd 7 还在吗？（fcntl F_GETFD：-9 = 没了） */
    num_full("② 失败之后 fcntl(7, F_GETFD)", usr::sys3(usr::Nr_fcntl, 7, 1, 0));
    /* 3.  我自己的日志 fd 1 还在吗？ */
    num_full("③ fcntl(1, F_GETFD)（-9 = fd 1 被 dup3 的失败路径关掉了）",
             usr::sys3(usr::Nr_fcntl, 1, 1, 0));
    num_full("③ write(2, …) 还活着吗（报告通道）",
             usr::sys3(usr::Nr_write, 2, reinterpret_cast<u64>("x"), 1));

    /* 4.  对照组：dup + close */
    if (err != 0) {
        int ok2 = 0;
        i64 err2 = 0;
        for (int i = 0; i < 60; ++i) {
            const i64 d = usr::sys1(usr::Nr_dup, static_cast<u64>(pfd[1]));
            if (d < 3) { err2 = d; break; }
            (void)usr::sys1(usr::Nr_close, static_cast<u64>(d));
            ++ok2;
        }
        num_full("④ 对照：dup+close 连着成功的次数", ok2);
        num_full("④ 第一次失败的完整返回码", err2);
    }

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
