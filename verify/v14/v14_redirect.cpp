/* ★ verifier t8 的独立探针 F：**单独**复现"busybox 的重定向把内核打死"。
 *
 * 探针 A 里 `busybox sh -c 'echo hi > /v14v-out || exit 5'` 的观测是：
 *   `EXCEPTION scause=0xf stval=0x0 sepc=0xac1d8 spp=0` + `PANIC: unhandled exception in S-mode`
 *   其中 `0xac1d8` 是 busybox 里的 `sb zero,0(zero)`（musl 的 `a_crash()`）。
 * 这个探针**只做那一件事**（1 次 clone），让复现不掺别的成分：
 *   · 正确行为 ⇒ sh 以 5 退出（重定向失败），本探针打印 PASS；
 *   · 内核 panic ⇒ 阻塞项（用户态的错误路径不得打死内核）。
 * 顺序上它排在**最后**也没关系 —— 它本来就是"预期会被打断"的那一个。
 */

#include "probe.hpp"

using namespace v14v;

extern "C" void _start(long argc, char** argv) noexcept
{
    (void)argc;
    (void)argv;
    begin("探针 F：busybox 重定向的单独复现");

    es("V14V INFO 即将执行：busybox sh -c 'echo hi > /v14v-out || exit 5'\n");
    const i64 rd = run_sh("echo hi > /v14v-out || exit 5");
    mark("busybox sh 的 \"> 不存在的文件\" 不打死内核（应回 5）", rd == 5, rd);

    const int rc = finish();
    (void)usr::sys1(usr::Nr_exit, static_cast<u64>(rc));
    for (;;) { }
}
