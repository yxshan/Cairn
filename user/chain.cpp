/** @brief 同一进程连续做两次 `execve` 的最小载体（t6 的 R2 判据，@see docs/v1/子代理-t6-修复说明.md）。
 *
 *   进程 A（`/init` 的 clone 子进程）：execve#1 -> /bin/chain
 *   同一个进程 A（现在跑 chain）：  execve#2 -> /bin/echo
 *   最后 /bin/echo 照常打印 argv 并以 7 退出（父进程按 `wait4` 的 code=7 判据判，判据不变；@see Makefile）。
 *
 * @resp    在本进程里做第 2 次 execve，把 `init` 给的 argv（就是 `{"echo", "hello-from-execve"}`）转发给 `/bin/echo`；
 *          并在本映像的 `_start` 里读回 `f8`，给出"execve 重置浮点环境"的证据（@see ADR-0020 第 ④ 条）。
 * @nonresp 不打印 argv（那是 echo 的事）、不判退出码（那是父进程 wait 的事）。
 * @onfail  第 2 次 execve 只有失败才会走到后面：那时打印 FAILED 并以 4 退出。
 * @note    为什么需要这一跳：trap 栈越界（见 `proc.hpp` 的 `Trap_stack_pages`）写的是 trap 栈页
 *          下面那一物理相邻帧。第一次 execve 时那一帧还是"本进程自己的用户栈页"（无害），
 *          但 execve 之后它已经被归还给帧池 —— 于是第二次 execve 期间它很可能正好是
 *          新地址空间的根表：越界就直接写坏内核刚建好的页表。所以"同一进程连续两次 execve"
 *          才能区分"1 页 trap 栈"与"够用的 trap 栈"。
 *
 * @note    浮点那条判据放在 `chain` 里而不是在 `fp` 里：`/bin/fp` 是带着 `f8 = 42.0` 来 execve 的
 *          （POSIX：exec 必须重置 FP），而"重置"这件事只能由被 exec 出来的新映像观察 ——
 *          同一个映像没法证明自己是从零开始的。
 *
 * @see docs/v1/子代理-t6-修复说明.md；浮点帧的完整记录见 @see docs/adr/0020-浮点进入trap帧.md。 */
#include "sys.hpp"
// @brief 入口：先读回 `f8` 并打印，再 execve(`/bin/echo`, 原样 argv)；`argc` 不参与判据。
extern "C" void _start(long argc, char** argv) noexcept
{
    (void)argc;
// 顺序纪律：必须在任何 write_str（= 任何一次 ecall）之前读 f8，否则读到的是被 trap 恢复过的值。
    // @see ADR-0020 第 ④ 条：被 execve 出来的新映像，f8 必须是 0（POSIX：exec 重置浮点环境）。
    const u64 f8 = usr::fp_read_f8();
    usr::write_str("chain: fp: execve reset f8=");
    usr::write_hex(f8);
    // 注意：这一句 `write_str` 本身是一次 trap —— 若 FP 保存/恢复把 f8 弄丢，下一次读也会露出来。
// 所以这里读一次就够判别"exec 有没有重置"。
    usr::write_str(f8 == 0 ? " -> RESET OK\n" : " -> BAD: execve did not reset FP\n");

    usr::write_str("chain: 第 1 个镜像；现在做第 2 次 execve -> /bin/echo\n");

    (void)usr::sys4(usr::Nr_execve, reinterpret_cast<u64>("/bin/echo"),
                    reinterpret_cast<u64>(argv), 0, 0);

    // 只有失败才会走到这里：execve 成功时本映像已被换掉，不会返回。
    usr::write_str("chain: 第 2 次 execve FAILED\n");
    (void)usr::sys1(usr::Nr_exit, 4);
    for (;;) { }
}
