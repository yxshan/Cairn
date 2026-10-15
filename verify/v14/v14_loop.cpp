/* ★ verifier t8 的独立探针 H：把"busybox 重定向打死内核"从"见过一次"变成"可复现/可量化"。
 *
 * 已知：
 *   · 探针 A 的第 1 次运行里它 panic 了（`sepc=0xac1d8` = musl 风格的 `a_crash()`）；
 *   · 探针 F / G（单独跑同一条命令）都没 panic。
 *   ⇒ 间歇 1/3。间歇的常见来源是**跨 `exec` 的资源泄漏**（每次 `fork+execve` 都会
 *     新建地址空间 / trap 栈 / 页面），或**调度/定时器**的时序。
 *
 * 本探针在**一次启动**里连续做 12 次 `fork + execve("sh -c 'echo hi > /x || exit 5'")`，
 * 每次都打印序号 —— 若它在第 k 次死掉，日志里就留下"第几次"，
 * 这是"泄漏累积型"与"纯随机型"的第一个判别点。
 * fork 预算：12 次 clone（`sched::Max_entities=16` ⇒ 一批次约 15 次）。
 */

#include "probe.hpp"

using namespace v14v;

extern "C" void _start(long argc, char** argv) noexcept
{
    (void)argc;
    (void)argv;
    begin("探针 H：12 次连续 busybox 重定向（追间歇复现）");

    int ok5 = 0;
    int other = 0;
    for (int i = 1; i <= 12; ++i) {
        es("V14V INFO 第 ");
        en(i);
        es(" 次：busybox sh -c 'echo hi > /x || exit 5'\n");
        const i64 rd = run_sh("echo hi > /v14v-out || exit 5");
        es("V14V INFO 第 ");
        en(i);
        es(" 次返回 = ");
        en(rd);
        es("\n");
        if (rd == 5) { ++ok5; } else { ++other; }
    }
    mark("12 次重定向都返回 5（每次都优雅失败）", ok5 == 12 && other == 0, ok5);
    info("非 5 的次数（-1 = clone 失败）", other);

    const int rc = finish();
    (void)usr::sys1(usr::Nr_exit, static_cast<u64>(rc));
    for (;;) { }
}
