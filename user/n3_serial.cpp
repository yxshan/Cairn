/**
 * @brief N3 用户侧串口探针，经真实 fd 访问字节流与权利。
 * @resp 检查终端就绪、收窄、派生和不同访问方向。
 * @nonresp 不读内核状态或设备寄存器。
 * @onfail 打印首个失败判据并退出非零。
 */
#include "sys.hpp"

namespace {
void require(bool condition, const char* label) noexcept
{
    if (condition) { return; }
    usr::write_str("n3: FAIL ");
    usr::write_str(label);
    usr::write_str("\n");
    (void)usr::sys1(usr::Nr_exit_group, 1);
    for (;;) {}
}

struct Poll_fd {
    int fd;
    unsigned short events;
    unsigned short revents;
};

i64 poll_read(int fd, bool wait) noexcept
{
    const u64 zero[2]{};
    Poll_fd p{fd, 1, 0};
    const i64 rc = usr::sys6(usr::Nr_ppoll, reinterpret_cast<u64>(&p), 1,
                            wait ? 0 : reinterpret_cast<u64>(zero), 0, 0, 0);
    return rc < 0 ? rc : p.revents;
}

i64 read_byte(int fd) noexcept
{
    unsigned char byte = 0;
    const auto rc = usr::sys3(usr::Nr_read, static_cast<u64>(fd),
                             reinterpret_cast<u64>(&byte), 1);
    if (rc == 0) { return -1; } // EOF 与读到 NUL 是不同结果。
    return rc == 1 ? byte : rc;
}

void check_authority() noexcept
{
    const auto alias = usr::sys1(usr::Nr_dup, 0);
    require(alias >= 3, "dup stdin");
    require(usr::sys2(usr::Nr_cap_rights_limit, static_cast<u64>(alias), 0) == 0, "narrow alias");
    require(read_byte(static_cast<int>(alias)) == -9, "narrowed alias rejected");
    require(poll_read(static_cast<int>(alias), false) == 0x20, "narrowed poll is POLLNVAL");
    require(usr::sys2(usr::Nr_cap_rights_limit, static_cast<u64>(alias), 1) == -1,
            "cannot restore read");
    require(usr::sys1(usr::Nr_cap_rights_get, 0) == 1, "original retains only read");
    require(usr::sys1(usr::Nr_cap_rights_get, 1) == 2, "stdout only write");
    require(read_byte(1) == -9, "stdout read rejected");
    require(usr::sys3(usr::Nr_write, 0, reinterpret_cast<u64>("!"), 1) == -9,
            "stdin write rejected");
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(alias));
}
} // namespace

extern "C" void _start(long, char**) noexcept
{
    usr::write_str("n3: READ\n");
    require(read_byte(0) == 'R', "blocking read byte");
    check_authority();
    require(poll_read(0, false) == 0, "empty poll");
    usr::write_str("n3: POLL\n");
    require(poll_read(0, true) == 1, "poll readable");
    require(read_byte(0) == 'x' && read_byte(0) == 0 && read_byte(0) == 'Z', "ordered raw bytes");
    require(poll_read(0, false) == 0, "drained poll");
    usr::write_str("n3: DONE\n");
    (void)usr::sys1(usr::Nr_exit_group, 0);
    for (;;) {}
}
