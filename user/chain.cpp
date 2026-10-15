/* 同一进程**连续 execve 两次**的最小载体（t6 的 R2 判据）。
 *
 *   进程 A（/init 的 clone 子进程）：execve#1 → /bin/chain
 *   同一个进程 A（现在跑 chain）：   execve#2 → /bin/echo
 *   →  /bin/echo 照常打印 argv 并以 7 退出（`wait4` 的 code=7 判据不变）
 *
 * **为什么需要这一跳**：trap 栈越界（见 `proc.hpp` 的 `Trap_stack_pages`）写的是
 * trap 栈页**下面那一物理相邻帧**。第一次 execve 时那一帧还是"本进程自己的用户栈页"
 * （无害），但 **execve 之后它已经被归还给帧池** —— 于是第二次 execve 期间它很可能
 * 正好是**新地址空间的根表**：越界就直接写坏内核刚建好的页表。
 * 所以"同一进程连续两次 execve"是能真正区分"1 页 trap 栈"与"够用的 trap 栈"的判据。
 *
 * 参数**原样转发**给 echo（`init` 给的 argv 就是 `{"echo", "hello-from-execve"}`），
 * 于是 echo 的 argv 门禁判据在两次 execve 之后仍然成立。*/

#include "sys.hpp"

extern "C" void _start(long argc, char** argv) noexcept
{
    (void)argc;

    usr::write_str("chain: 第 1 个镜像；现在做第 2 次 execve -> /bin/echo\n");

    (void)usr::sys4(usr::Nr_execve, reinterpret_cast<u64>("/bin/echo"),
                    reinterpret_cast<u64>(argv), 0, 0);

    /* 只有失败才会走到这里 */
    usr::write_str("chain: 第 2 次 execve FAILED\n");
    (void)usr::sys1(usr::Nr_exit, 4);
    for (;;) { }
}
