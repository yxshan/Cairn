/** @brief V10 验收的一半（@see docs/v1/待完成清单.md §2.3）：被 `execve("/bin/echo")` 装载出来的最小程序。
 * @resp    打印自己的 `argv`，再以退出码 7 结束 —— 父进程用 `wait4` 把它读回来打印 `code=7`（@see Makefile）。
 * @nonresp 不做系统调用语义验收（那是 `b3` 的事），不测信号（那是 `init` 的 signal_tests）。
 * @onfail  本程序没有失败路径：唯一可能失败的 `execve` 失败时它根本不会运行。
 * @note    退出码必须非 0（7）：若用 0，父进程分不清"传过来了"和"压根没传"。 */
#include "sys.hpp"
// @brief 入口：内核按 RISC-V ELF psABI 把 `argc`/`argv` 放在 `a0`/`a1`（栈顶另摆了同一份）。
// @post  在串口打印 `echo: argv = <arg0> <arg1> …`，然后 exit(7)；正常路径不返回。
extern "C" void _start(long argc, char** argv) noexcept
{
// 先打一行固定串：它在串口上出现即说明 execve 装载成功 —— 即使 argv 那一环坏了也能分开"没跑"与"跑错"。
    usr::write_str("echo: hello from exec\n");

    // 打印自己的参数 —— 这就是 V10 的 B1 判据：argv 必须跨越 execve 原样到达新映像（@see 同上 §2.3）。
// 实测轨迹（踩坑记录）：机制刚通时 `argv[1]` 已打印正确，而 `argv[0]` 还是坏的（根因见 @see 同上 §2.5）。
// 修复后 make test 判的就是这一整行（`hello-from-execve` 必须出现在 argv 回显里），参数一个不少、顺序不变。
    usr::write_str("echo: argv =");
    for (long i = 0; i < argc; ++i) {
        usr::write_str(" ");
        usr::write_str(argv[i]);
    }
    usr::write_str("\n");
    (void)usr::sys1(usr::Nr_exit, 7);
    for (;;) { }
}




