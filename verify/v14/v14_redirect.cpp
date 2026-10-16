/**
 * @brief 独立探针 F：单独复现"busybox 的重定向把内核打死"。
 *
 * 探针 A 里 `busybox sh -c 'echo hi > /v14v-out || exit 5'` 的观测是：
 *   `EXCEPTION scause=0xf stval=0x0 sepc=0xac1d8 spp=0` + `PANIC: unhandled exception in S-mode`
 *   其中 `0xac1d8` 是 busybox 里的 `sb zero,0(zero)`（musl 的 `a_crash()`）。
 * 这个探针只做那一件事（1 次 clone），让复现不掺别的成分：
 *   · 正确行为 则 sh 以 5 退出（重定向失败），本探针打印 PASS；
 *   · 内核 panic 则 阻塞项（用户态的错误路径不得打死内核）。
 * 顺序上它排在最后也没关系 —— 它本来就是"预期会被打断"的那一个。

 *
 * @resp    单独复现"busybox 的重定向把内核打死"这一个现象，把触发条件缩到最小。
 * @nonresp 不等同于探针 H 的循环计数；这里只求一次干净的复现。
 * @onfail  内核 panic 即记录 scause/stval/sepc 三个值 —— 它们是定位指令的依据。
 */

#include "probe.hpp"

using namespace v14v;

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
    begin("探针 F：busybox 重定向的单独复现");

    es("V14V INFO 即将执行：busybox sh -c 'echo hi > /v14v-out || exit 5'\n");
    const i64 rd = run_sh("echo hi > /v14v-out || exit 5");
    mark("busybox sh 的 \"> 不存在的文件\" 不打死内核（应回 5）", rd == 5, rd);

    const int rc = finish();
    (void)usr::sys1(usr::Nr_exit, static_cast<u64>(rc));
    for (;;) { }
}
