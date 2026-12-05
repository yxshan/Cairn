/**
 * @brief 用 Shell 显式准备的标准描述符启动一个静态映像。
 * @resp 打开调用者选择的映像，提交三项授予，等待并传回退出状态。
 * @nonresp 文件重定向和持久化由调用者管理。
 * @onfail 诊断写入 fd 2，启动失败返回 125。
 */
#include "sys.hpp"

namespace {

u64 address(const void* p) noexcept { return reinterpret_cast<u64>(p); }

void diagnostic(const char* text) noexcept
{
    u64 size = 0;
    while (text[size] != '\0') { ++size; }
    (void)usr::sys3(usr::Nr_write, 2, address(text), size);
}

int run(long argc, char** argv) noexcept
{
    if (argc < 2) {
        diagnostic("usage: cairn-run IMAGE [ARGS...] < INPUT > OUTPUT\n");
        return 125;
    }
    constexpr u64 cwd = static_cast<u64>(-100);
    const auto image = usr::sys4(usr::Nr_openat, cwd, address(argv[1]), 0, 0);
    if (image < 0) { diagnostic("cairn-run: cannot open image\n"); return 125; }
    const u64 stdio[]{0, 1, 2};
    const auto pid = usr::sys4(usr::Nr_spawn_fds, static_cast<u64>(image), address(argv + 1),
                              0, address(stdio));
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(image));
    if (pid < 0) { diagnostic("cairn-run: launch rejected (check image and stdio grants)\n"); return 125; }
    int status = 0;
    i64 waited = -4;
    while (waited == -4) {
        waited = usr::sys4(usr::Nr_wait4, static_cast<u64>(pid), address(&status), 0, 0);
    }
    if (waited != pid) { diagnostic("cairn-run: wait failed\n"); return 125; }
    return (status & 127) != 0 ? 128 + (status & 127) : (status >> 8) & 255;
}

} // namespace

extern "C" void _start(long argc, char** argv) noexcept
{
    (void)usr::sys1(usr::Nr_exit_group, static_cast<u64>(run(argc, argv)));
    for (;;) {}
}
