/**
 * @brief 同步一个现有普通文件或目录。
 * @resp 以指定的路径打开对象，报告既有 fsync 的实际结果。
 * @nonresp 不求值其它路径，也不创建或截断对象。
 * @onfail 参数、打开或同步失败时写标准错误并以非零退出。
 */
#include "sys.hpp"

namespace {

u64 address(const void* ptr) noexcept { return reinterpret_cast<u64>(ptr); }

void diagnostic(const char* text) noexcept
{
    u64 len = 0;
    while (text[len] != '\0') { ++len; }
    (void)usr::sys3(usr::Nr_write, 2, address(text), len);
}

bool directory_option(const char* arg) noexcept
{
    return arg[0] == '-' && arg[1] == 'd' && arg[2] == '\0';
}

u64 run(long argc, char** argv) noexcept
{
    const bool directory = argc == 3 && directory_option(argv[1]);
    if (!directory && (argc != 2 || directory_option(argv[1]))) {
        diagnostic("usage: cairn-sync [-d] PATH\n");
        return 2;
    }
    constexpr u64 cwd = static_cast<u64>(-100);
    const auto fd = usr::sys4(usr::Nr_openat, cwd, address(argv[directory ? 2 : 1]),
                              directory ? 0x10000 : 1, 0);
    if (fd < 0) { diagnostic("cairn-sync: cannot open path\n"); return 1; }
    const auto result = usr::sys1(usr::Nr_fsync, static_cast<u64>(fd));
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(fd));
    if (result == 0) { return 0; }
    diagnostic("cairn-sync: fsync failed\n");
    return 1;
}

} // namespace

extern "C" void _start(long argc, char** argv) noexcept
{
    (void)usr::sys1(usr::Nr_exit_group, run(argc, argv));
    for (;;) {}
}
