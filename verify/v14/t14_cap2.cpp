/**
 * @brief 复核探针：能力预算到底在哪里掉的？
 * 观测（原始日志在那一轮的 raw 目录，文件名 t14_cap.log）：一个全新的 `/init` 里
 * `dup3(管道写端 则 7)` 连做 60 次都成功；
 * 但 t14_writer 的第 2 格起（fork 出来的子进程里）第一次 `dup3` 就回 -24（-EMFILE）。
 * 本探针把预算画出来：
 *   A 父进程一开始能连做几次   B fork 出来的子进程能连做几次
 *   C 子进程退出之后再数一次    D 连着 fork 5 次之后再数一次
 *   E 之后 pipe2+close 20 轮，再数一次
 * ⚠️ 用户程序不能有 .bss。
 *
 * @resp    把能力预算画出来：父进程、fork 出来的子进程、子进程退出之后、连续 fork 5 次之后，各能连做几次 `dup3`。
 * @nonresp 不做修复；只提供"预算在哪里掉的"四组对照数字。
 * @onfail  任一组的第一次 `dup3` 就失败时，说明前置的 fork 改变了预算 —— 报出组号与返回值。
 */

#include "probe.hpp"

using namespace v14v;

namespace {

/* 最多试 100 次 `dup3(w 则 7)`，返回成功次数；把第一次失败的完整返回码写进 *err。 */
[[nodiscard]] int count_dup3(i64 w, i64* err) noexcept
{
    int ok = 0;
    *err = 0;
    for (int i = 0; i < 100; ++i) {
        const i64 r = usr::sys3(usr::Nr_dup3, static_cast<u64>(w), 7, 0);
        if (r != 7) { *err = r; break; }
        ++ok;
    }
    return ok;
}

void show(const char* tag, int n, i64 e) noexcept
{
    es("V14V INFO ");
    es(tag);
    es("：成功 ");
    en(n);
    es(" 次；第一次失败 = ");
    en(e);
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
    begin("探针 T14-CAP2：能力预算在哪里掉");

    u32 pfd[2] = { 0, 0 };
    if (usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(pfd), 0) != 0) {
        const int r = finish(); (void)usr::sys1(usr::Nr_exit, static_cast<u64>(r)); for (;;) { }
    }
    i64 e = 0;
    const int a = count_dup3(static_cast<i64>(pfd[1]), &e);
    show("A 父进程（一开始）", a, e);

    /* B：fork 出来的子进程能连做几次 */
    {
        const i64 kid = usr::sys0(usr::Nr_clone);
        if (kid == 0) {
            i64 ce = 0;
            const int c = count_dup3(static_cast<i64>(pfd[1]), &ce);
            show("B 子进程（刚 fork 出来）", c, ce);
            (void)usr::sys1(usr::Nr_exit, 0);
            for (;;) { }
        }
        u64 st = 0;
        (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid), reinterpret_cast<u64>(&st), 0, 0);
    }

    i64 e2 = 0;
    const int c2 = count_dup3(static_cast<i64>(pfd[1]), &e2);
    show("C 父进程（子进程退出之后）", c2, e2);

    /* D：连着 fork 5 次（每个子进程立刻退出）之后再数 */
    for (int i = 0; i < 5; ++i) {
        const i64 kid = usr::sys0(usr::Nr_clone);
        if (kid == 0) { (void)usr::sys1(usr::Nr_exit, 0); for (;;) { } }
        u64 st = 0;
        (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid), reinterpret_cast<u64>(&st), 0, 0);
    }
    i64 e3 = 0;
    const int d = count_dup3(static_cast<i64>(pfd[1]), &e3);
    show("D 父进程（又 fork 5 次之后）", d, e3);

    /* E：pipe2 + close 20 轮（每次 2 个能力，应该全回收） */
    for (int i = 0; i < 20; ++i) {
        u32 q[2] = { 0, 0 };
        if (usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(q), 0) != 0) { break; }
        (void)usr::sys1(usr::Nr_close, static_cast<u64>(q[0]));
        (void)usr::sys1(usr::Nr_close, static_cast<u64>(q[1]));
    }
    i64 e4 = 0;
    const int f = count_dup3(static_cast<i64>(pfd[1]), &e4);
    show("E 父进程（20 轮 pipe2+close 之后）", f, e4);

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
