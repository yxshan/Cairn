/* V10：被 `execve("/bin/echo")` 装载出来的程序。
 *
 * **用一个非零退出码（7）** —— 父进程打印出 `code=7` 才能证明
 * 退出码真的穿过了 `wait4`（若用 0，父进程分不清"传过来了"和"没传"）。*/

#include "sys.hpp"

/* ★ B1：打印**自己的参数** —— 这就是 B1 的判据。 */
extern "C" void _start(long argc, char** argv) noexcept
{

    usr::write_str("echo: hello from exec\n");

    /* ★ B1：打印**自己的参数**。
     *   实测机制已通（`argv[1]` 打印出正确的 `hello-from-execve`），
     *   但 **`argv[0]` 是坏的** —— 见 docs/v1/待完成清单.md §2.3。 */
    usr::write_str("echo: argv =");
    for (long i = 0; i < argc; ++i) {
        usr::write_str(" ");
        usr::write_str(argv[i]);
    }
    usr::write_str("\n");
    (void)usr::sys1(usr::Nr_exit, 7);
    for (;;) { }
}




