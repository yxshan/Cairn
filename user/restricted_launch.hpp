/**
 * @brief 用户态显式句柄启动与等待。
 * @resp 提交标准描述符授予并把等待状态映射为调用者可报告的退出码。
 * @nonresp 不打开文件、不收窄来源权利、不输出诊断。
 * @onfail 保留 syscall 返回的负 errno。
 */
#ifndef CAIRN_USER_RESTRICTED_LAUNCH_HPP
#define CAIRN_USER_RESTRICTED_LAUNCH_HPP
#include "sys.hpp"

namespace usr {

/// @brief 启动一个打开的映像，按顺序授予标准输入、输出、诊断句柄。
struct Stdio_grants {
    u64 input;
    u64 output;
    u64 diagnostic;
};
static_assert(sizeof(Stdio_grants) == 24);

[[nodiscard]] inline i64 spawn_with_stdio(u64 image, const char* const* argv,
                                          const Stdio_grants& stdio) noexcept
{
    return sys4(Nr_spawn_fds, image, reinterpret_cast<u64>(argv), 0,
                reinterpret_cast<u64>(&stdio));
}

/// @brief 返回 Shell 退出状态，等待本身失败则返回负 errno。
[[nodiscard]] inline i64 wait_for_exit(i64 pid) noexcept
{
    int status = 0;
    i64 waited = -4;
    while (waited == -4) {
        waited = sys4(Nr_wait4, static_cast<u64>(pid), reinterpret_cast<u64>(&status), 0, 0);
    }
    if (waited != pid) { return waited < 0 ? waited : -10; }
    const int signal = status & 127;
    return signal != 0 ? 128 + signal : (status >> 8) & 255;
}

} // namespace usr
#endif
