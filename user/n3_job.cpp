/**
 * @brief 在实际前台或后台进程中验证终端授权，并提供纯用户态的中断探针。
 * @resp 查询分组、验证拒绝语义，通过 stderr 表明管道成员已开始运行。
 * @nonresp 不注入信号，信号须经真实串口和内核投递。
 * @onfail 首条判据失败即退出非零。
 */
#include "sys.hpp"

namespace {
constexpr u64 Get_foreground = 0x540f;
constexpr u64 Set_foreground = 0x5410;

void require(bool condition, const char* why) noexcept
{
    if (condition) { return; }
    usr::write_str("n33: FAIL ");
    usr::write_str(why);
    usr::write_str("\n");
    (void)usr::sys1(usr::Nr_exit_group, 1);
    for (;;) {}
}

i64 foreground(u64 fd, u64 request, int& group) noexcept
{
    return usr::sys3(usr::Nr_ioctl, fd, request, reinterpret_cast<u64>(&group));
}

void check_rights() noexcept
{
    const auto group = usr::sys1(usr::Nr_getpgid, 0);
    int watched = 0;
    require(foreground(2, Get_foreground, watched) == 0 && watched == group, "job owns foreground");
    require(usr::sys1(usr::Nr_cap_rights_get, 2) == 6, "explicit foreground grant");
    const auto alias = usr::sys1(usr::Nr_dup, 2);
    require(alias >= 3, "duplicate terminal");
    const auto fd = static_cast<u64>(alias);
    require(usr::sys2(usr::Nr_cap_rights_limit, fd, 2) == 0, "remove Foreground");
    require(foreground(fd, Set_foreground, watched) == -1, "write-only terminal cannot set foreground");
    require(foreground(0, Set_foreground, watched) == -1, "read-only terminal cannot set foreground");
    int unknown = 65535;
    require(foreground(2, Set_foreground, unknown) == -1, "cannot select missing group");
    require(usr::sys2(usr::Nr_setpgid, 1, 0) == -3, "cannot change parent's group");
    require(foreground(2, Get_foreground, watched) == 0 && watched == group, "foreground unchanged on refusal");
    usr::write_str("n33: rights OK\n");
}

void check_background() noexcept
{
    const auto group = usr::sys1(usr::Nr_getpgid, 0);
    int watched = 0;
    require(foreground(2, Get_foreground, watched) == 0 && watched != group, "background group differs");
    char byte = 0;
    require(usr::sys3(usr::Nr_read, 0, reinterpret_cast<u64>(&byte), 1) == -5, "background read refused");
    usr::write_str("n33: background read refused\n");
}

[[noreturn]] void spin() noexcept
{
    static constexpr char ready[] = "n33: spin ready\n";
    (void)usr::sys3(usr::Nr_write, 2, reinterpret_cast<u64>(ready), sizeof(ready) - 1);
    for (;;) { asm volatile("" ::: "memory"); }
}
} // namespace

extern "C" void _start(long argc, char** argv) noexcept
{
    require(argc == 2, "expected probe mode");
    switch (argv[1][0]) {
    case 'b': check_background(); break;
    case 'r': check_rights(); break;
    case 's': spin();
    default: require(false, "unknown probe mode");
    }
    (void)usr::sys1(usr::Nr_exit_group, 0);
    for (;;) {}
}
