/**
 * @brief 用已有的 execve 路径启动固定的 BusyBox 交互 shell。
 * @resp 提供 shell 的参数及最小环境，保留引导授予的 0/1/2。
 * @nonresp 不解析命令，不提供终端行规程。
 * @onfail execve 失败时退出非零。
 */
#include "sys.hpp"

extern "C" void _start(long, char**) noexcept
{
    const char* const args[]{"sh", "-i", "+m", nullptr};
    const char* const env[]{"PATH=/bin", "TERM=vt100", "PS1=cairn$ ", nullptr};
    (void)usr::sys3(usr::Nr_execve, reinterpret_cast<u64>("/bin/busybox"),
                    reinterpret_cast<u64>(args), reinterpret_cast<u64>(env));
    usr::write_str("cairn: cannot start BusyBox shell\n");
    (void)usr::sys1(usr::Nr_exit_group, 127);
    for (;;) {}
}
