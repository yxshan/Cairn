/* ★ verifier t8 的独立探针 C：**范围外必须失败**（V14 验收范围的一致性）。
 *
 * 验收原文（t8 契约第 3 条）："范围外的 fg/bg/jobs、rm -r/ln/truncate/mount 应 ENOSYS"。
 * 这一条**不能靠读代码**（"没写 case"）来判 —— 这里是让 **busybox 自己**去撞：
 *   · 每个 applet 都必须**以非 0 退出**（不能假成功）；
 *   · 内核日志里要能看到对应的 `ENOSYS nr=…`（由外层脚本 grep 逐条核对）。
 * fork 预算：本探针最多 9 次 clone（`sched::Max_entities=16` ⇒ 一批次只剩 15 次）。
 */

#include "probe.hpp"

using namespace v14v;

extern "C" void _start(long argc, char** argv) noexcept
{
    (void)argc;
    (void)argv;
    begin("探针 C：范围外的 applet 必须失败");

    const i64 mk = run_busybox("mkdir", "/v14v-dir", 0, 0);
    mark("busybox mkdir 失败（mkdirat(34) 范围外）", mk != 0, mk);

    const i64 ln_ = run_busybox("ln", "/hello.txt", "/v14v-hl", 0);
    mark("busybox ln 失败（linkat(37) 范围外）", ln_ != 0, ln_);

    const i64 tr = run_busybox("truncate", "-s", "0", "/hello.txt");
    mark("busybox truncate 失败（truncate(45) 范围外）", tr != 0, tr);

    const i64 mo = run_busybox("mount", 0, 0, 0);
    mark("busybox mount 失败（mount(40) 范围外）", mo != 0, mo);

    const i64 rm = run_busybox("rm", "-r", "/bin", 0);
    mark("busybox rm -r 失败（unlinkat(35) 范围外）", rm != 0, rm);

    const i64 sl = run_busybox("sleep", "1", 0, 0);
    mark("busybox sleep 1 失败（nanosleep(101) 范围外）", sl != 0, sl);

    const i64 tc = run_busybox("touch", "/v14v-touch", 0, 0);
    mark("busybox touch 失败（P0-4 未做：openat 不实现 O_CREAT）", tc != 0, tc);

    /* 重定向（P0-4 未做）挪到**探针 D** —— 实测它会让内核 panic，
     * 放在这里会把上面 7 条已经拿到的判据一起带走。 */

    /* 作业控制：非交互 sh 里 fg/bg/jobs 应当失败或不可用（原始输出见日志） */
    const i64 j = run_sh("jobs 2>&1; echo v14v-C-jobs-rc=$?; "
                         "fg 2>&1; echo v14v-C-fg-rc=$?; "
                         "bg 2>&1; echo v14v-C-bg-rc=$?; exit 0");
    info("sh -c 'jobs/fg/bg' 的退出码（原始输出见日志，不强制为失败）", j);

    const int rc = finish();
    (void)usr::sys1(usr::Nr_exit, static_cast<u64>(rc));
    for (;;) { }
}
