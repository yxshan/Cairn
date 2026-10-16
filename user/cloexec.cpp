/* ★ t13/G5：`FD_CLOEXEC` 的**兑现判据** —— 由**被 exec 出来的新映像**检查。
 *
 * 为什么必须是新映像：`FD_CLOEXEC` 的语义是"execve 时关闭"，所以只有 exec 之后
 * 的那个程序才能观察它。父进程把 `/hello.txt` 接到 **fd 9** 上并置 `FD_CLOEXEC`，
 * 然后 execve 本程序；这里在 `_start` 第一句查 fd 9 —— 期望 `-EBADF`。
 *
 * 判据（可失败）：fd 9 还在 ⇒ 打印 FAIL 并以非 0 退出。 */

#include "sys.hpp"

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
