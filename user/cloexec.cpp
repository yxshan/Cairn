/** @brief `FD_CLOEXEC` 的兑现判据（@see docs/v1/子代理-t13-修复说明.md）：由被 exec 出来的新映像检查 fd 9 是否已经消失。
 * @resp    在 `_start` 第一句用 `fcntl(fd 9, F_GETFD)` 回读 fd 9 —— 期望 `-EBADF`(-9)；
 *          把结果打成 `cloexec: OK` 或 `cloexec: FAIL`，相应地以 0 / 1 退出。
 * @nonresp 不负责把 fd 9 接上去（那是父进程 `b3` 做的），也不自己 execve —— 它只是观察者。
 * @onfail  fd 9 还在时就打印 FAIL 并以非 0 退出。判据本身可失败，绝不允许静默通过。
 * @note    为什么必须由新映像来判：FD_CLOEXEC 的语义就是"execve 时关闭"，所以只有 exec 之后的
 *          那个程序才能观察到它。父进程把 `/hello.txt` 接到 fd 9 上并置 CLOEXEC，再 execve 本程序。 */

#include "sys.hpp"
// @brief 入口：只做一件事 —— 回读 fd 9 的 FD_CLOEXEC 状态；`argc`/`argv` 与判据无关（这里不读）。
extern "C" void _start(long argc, char** argv) noexcept
{
    (void)argc;
    (void)argv;
    const i64 r = usr::sys3(usr::Nr_fcntl, 9, 1 /*F_GETFD*/, 0);
    if (r == -9) {
        usr::write_str("cloexec: OK fd 9 已在 execve 时关闭\n");
        (void)usr::sys1(usr::Nr_exit, 0);
    } else {
        usr::write_str("cloexec: FAIL fd 9 仍然存在（FD_CLOEXEC 没有兑现） = ");
        usr::write_num(static_cast<u64>(r));
        usr::write_str("\n");
        (void)usr::sys1(usr::Nr_exit, 1);
    }
    for (;;) { }
}
