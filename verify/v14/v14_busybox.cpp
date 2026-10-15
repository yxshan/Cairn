/* ★ verifier t8 的独立探针 B：**busybox 本体**的功能 applet（第三方二进制 = 最强独立证据）。
 *
 * 判据的组织方式：每一条都让 busybox 自己产生**可与主机独立对照**的输出：
 *   · `cat /hello.txt` 必须原样打出主机的 25 字节（`verify/v14/run.sh` 里对同一文件 od）；
 *   · `sha256sum /hello.txt` 的哈希必须等于**主机**算出的 sha256；
 *   · `wc -c` 必须是 25；`pwd` 必须是 "/"；`ls -l` 的权限段必须是 -rw-r--r--。
 * 这样"内核没 panic"与"busybox 真跑起来了"是两件事，后者有可判别的字节级判据。
 *
 * fork 预算：本探针最多 10 次 clone（`sched::Max_entities=16` ⇒ 一批次只剩 15 次）。
 * 输出：`V14V PASS|FAIL|INFO ...` / 结尾 `V14V DONE checks=N fails=M`
 */

#include "probe.hpp"

using namespace v14v;

extern "C" void _start(long argc, char** argv) noexcept
{
    (void)argc;
    (void)argv;
    begin("探针 B：busybox 功能 applet");

    /* 1) V14 的招牌判据：`sh -c 'echo ...'`（musl + sh + 内建 echo） */
    const i64 s1 = run_sh("echo v14v-B-sh-ok");
    mark("busybox sh -c 'echo v14v-B-sh-ok' 退出码 0", s1 == 0, s1);

    /* 2) uname -m ⇒ 走 uname(160) */
    const i64 u = run_busybox("uname", "-m", 0, 0);
    mark("busybox uname -m 退出码 0", u == 0, u);

    /* 3) cat：字节级对照主机的 25 字节 "hello from the initramfs\n" */
    const i64 c = run_busybox("cat", "/hello.txt", 0, 0);
    mark("busybox cat /hello.txt 退出码 0", c == 0, c);

    /* 4) sha256sum：主机侧独立算同一个 sha256（openat+read+write 全链路） */
    const i64 h = run_busybox("sha256sum", "/hello.txt", 0, 0);
    info("busybox sha256sum /hello.txt 退出码", h);

    /* 5) wc -c ⇒ 必须与主机上的 25 一致 */
    const i64 w = run_busybox("wc", "-c", "/hello.txt", 0);
    mark("busybox wc -c /hello.txt 退出码 0", w == 0, w);

    /* 6) pwd ⇒ 走 getcwd(17) */
    const i64 p = run_busybox("pwd", 0, 0, 0);
    mark("busybox pwd 退出码 0", p == 0, p);

    /* 7) ls -l ⇒ 走 newfstatat / getdents64 */
    const i64 l = run_busybox("ls", "-l", "/hello.txt", 0);
    mark("busybox ls -l /hello.txt 退出码 0", l == 0, l);

    /* 8) head -c 5 ⇒ 读前 5 字节，输出必须是 "hello" */
    const i64 hd = run_busybox("head", "-c", "5", "/hello.txt");
    mark("busybox head -c 5 /hello.txt 退出码 0", hd == 0, hd);

    /* 9) sh 的 test 内建：文件真的存在 */
    const i64 t = run_sh("if [ -f /hello.txt ]; then echo v14v-B-test-yes; exit 0; else exit 7; fi");
    mark("busybox sh 的 [ -f /hello.txt ] 为真", t == 0, t);

    /* 10) 范围外的作业控制：fg/bg/jobs（非交互 sh 里应力竭并报错，不能假成功） */
    const i64 j = run_sh("jobs 2>&1; echo v14v-B-jobs-rc=$?; "
                         "fg 2>&1; echo v14v-B-fg-rc=$?; "
                         "bg 2>&1; echo v14v-B-bg-rc=$?; exit 0");
    info("sh -c 'jobs/fg/bg' 的退出码（原始输出见日志）", j);

    const int rc = finish();
    (void)usr::sys1(usr::Nr_exit, static_cast<u64>(rc));
    for (;;) { }
}
