/**
 * @brief 校验显式授予启动的文件边界、共享 OFD 以及真实 BusyBox 行为。
 * @resp 以父进程、受限子进程和未修改的 BusyBox 分别执行观察。
 * @nonresp 不负责数据卷重启或宿主串口验收。
 * @onfail 任一判据失败返回非零。
 */
#include "sys.hpp"

namespace {

constexpr u64 Cwd = static_cast<u64>(-100);
constexpr char Input[] = "/hello.txt";
constexpr char Output[] = "/n6-output";
constexpr char Payload[] = "hello from the initramfs\n";
constexpr u64 Payload_size = sizeof(Payload) - 1;
int checks = -1;
int failures = -1;

u64 address(const void* p) noexcept { return reinterpret_cast<u64>(p); }

void check(bool pass, const char* label) noexcept
{
    ++checks;
    if (!pass) { ++failures; }
    usr::write_str(pass ? "n6: OK " : "n6: FAIL ");
    usr::write_str(label);
    usr::write_str("\n");
}

i64 open(const char* name, u64 flags = 0, u64 dir = Cwd) noexcept
{
    return usr::sys4(usr::Nr_openat, dir, address(name), flags, 0644);
}

i64 read(u64 fd, char* buf, u64 size) noexcept
{
    return usr::sys3(usr::Nr_read, fd, address(buf), size);
}

i64 write(u64 fd, const char* buf, u64 size) noexcept
{
    return usr::sys3(usr::Nr_write, fd, address(buf), size);
}

void close(u64 fd) noexcept { (void)usr::sys1(usr::Nr_close, fd); }

bool same(const char* a, const char* b) noexcept
{
    while (*a == *b) {
        if (*a == 0) { return true; }
        ++a; ++b;
    }
    return false;
}

i64 launch(u64 image, const char* const* args, const u64 (&stdio)[3],
           const char* const* env = nullptr) noexcept
{
    return usr::sys4(usr::Nr_spawn_fds, image, address(args), address(env), address(stdio));
}

bool waited(i64 pid, int expected) noexcept
{
    int status = 0;
    return pid > 0 && usr::sys4(usr::Nr_wait4, static_cast<u64>(pid), address(&status), 0, 0) == pid
        && status == (expected << 8);
}

bool cwd_is_root() noexcept
{
    char cwd[4]{};
    return usr::sys2(usr::Nr_getcwd, address(cwd), sizeof(cwd)) > 0 && same(cwd, "/");
}

bool paths_are_denied() noexcept
{
    alignas(8) u8 stat[128]{};
    return open(Input) == -13 && open("hello.txt") == -13 && open("../hello.txt") == -13
        && open("/n6-missing/child") == -13 && open("/n6-unauthorized", 0x41) == -13
        && open("hello.txt", 0, 0) == -20
        && usr::sys4(usr::Nr_newfstatat, Cwd, address(Input), address(stat), 0) == -13
        && usr::sys4(usr::Nr_newfstatat, Cwd, address("/n6-missing/child"), address(stat), 0) == -13
        && usr::sys1(usr::Nr_chdir, address("/")) == -13
        && usr::sys1(usr::Nr_chdir, address("/bin")) == -13;
}

bool grants_are_narrow() noexcept
{
    char byte{};
    alignas(8) u8 stat[128]{};
    return usr::sys1(usr::Nr_cap_rights_get, 0) == 1
        && usr::sys1(usr::Nr_cap_rights_get, 1) == 16
        && usr::sys1(usr::Nr_cap_rights_get, 2) == 2
        && usr::sys1(usr::Nr_cap_rights_get, 3) == -9
        && read(1, &byte, 1) == -9 && write(0, "x", 1) == -9
        && usr::sys2(usr::Nr_fstat, 0, address(stat)) == -13
        && usr::sys4(usr::Nr_fcntl, 0, 1, 0, 0) == 0;
}

int restricted(long argc, char** argv, char** env) noexcept
{
    if (argc != 2 || !same(argv[1], "child") || !env[0] || !same(env[0], "N6=explicit") || env[1]) {
        return 10;
    }
    if (!cwd_is_root() || !paths_are_denied()) { return 11; }
    if (!grants_are_narrow()) { return 12; }
    const char* echo[]{"/bin/echo", nullptr};
    if (usr::sys3(usr::Nr_execve, address(echo[0]), address(echo), 0) != -13) { return 13; }
    const u64 stdio[]{0, 1, 2};
    if (usr::sys0(usr::Nr_clone) != -1 || launch(0, echo, stdio) != -1) { return 14; }
    char buf[sizeof(Payload)]{};
    if (read(0, buf, Payload_size) != static_cast<i64>(Payload_size) || !same(buf, Payload)) { return 15; }
    if (write(1, buf, Payload_size) != static_cast<i64>(Payload_size)) { return 16; }
    constexpr char diagnostic[] = "n6: restricted child diagnostics OK\n";
    return write(2, diagnostic, sizeof(diagnostic)-1) == static_cast<i64>(sizeof(diagnostic)-1) ? 23 : 17;
}

void check_rejection(u64 image, u64 input, u64 output) noexcept
{
    const char* args[]{"/bin/n6", "child", nullptr};
    const u64 stdio[]{input, output, 2};
    const u64 missing[]{input, output, 999};
    const u64 unwriteable[]{input, input, 2};
    check(launch(image, args, missing) == -9, "invalid grant is EBADF");
    check(launch(image, args, unwriteable) == -13, "grant cannot amplify file rights");
    check(usr::sys4(usr::Nr_spawn_fds, image, address(args), 0, 1) == -14, "invalid stdio pointer is EFAULT");
    check(launch(input, args, stdio) == -8, "non-ELF file is ENOEXEC");
    const auto narrowed = open("/bin/n6");
    check(narrowed >= 3 && usr::sys2(usr::Nr_cap_rights_limit, static_cast<u64>(narrowed), 1) == 0
          && launch(static_cast<u64>(narrowed), args, stdio) == -13, "image requires Execute");
    close(static_cast<u64>(narrowed));
    check(usr::sys4(usr::Nr_wait4, static_cast<u64>(-1), 0, 1, 0) == -10,
          "rejections leave no child");
}

void check_launches(u64 image, u64 input, u64 output) noexcept
{
    const u64 stdio[]{input, output, 2};
    const char* args[]{"/bin/n6", "child", nullptr};
    const char* env[]{"N6=explicit", nullptr};
    const auto pid = launch(image, args, stdio, env);
    close(image);
    check(waited(pid, 23), "restricted child has only declared authority and passes argument ABI");
    char byte{};
    check(read(input, &byte, 1) == 0, "parent and child share the input OFD offset");
    const auto busybox = static_cast<u64>(open("/bin/busybox"));
    const char* cat[]{"/bin/busybox", "cat", nullptr};
    check(usr::sys3(usr::Nr_lseek, input, 0, 0) == 0 && waited(launch(busybox, cat, stdio), 0),
          "unmodified BusyBox cat consumes only stdio");
    close(busybox);
    check(usr::sys3(usr::Nr_lseek, output, 0, 1) == static_cast<i64>(2 * Payload_size),
          "both children share the output OFD offset");
    const auto result = static_cast<u64>(open(Output));
    char buf[sizeof(Payload)]{};
    check(read(result, buf, Payload_size) == static_cast<i64>(Payload_size) && same(buf, Payload)
          && read(result, buf, Payload_size) == static_cast<i64>(Payload_size) && same(buf, Payload)
          && read(result, &byte, 1) == 0, "both launches produce the expected output bytes");
    close(result);
}

int parent() noexcept
{
    checks = 0;
    failures = 0;
    const auto image = open("/bin/n6");
    const auto input = open(Input, 0x80000);
    const auto output = open(Output, 0x241);
    check(image >= 3 && input >= 3 && output >= 3, "parent prepares regular files");
    if (failures != 0) { return 1; }
    check_rejection(static_cast<u64>(image), static_cast<u64>(input), static_cast<u64>(output));
    check_launches(static_cast<u64>(image), static_cast<u64>(input), static_cast<u64>(output));
    close(static_cast<u64>(input));
    close(static_cast<u64>(output));
    (void)usr::sys3(usr::Nr_unlinkat, Cwd, address(Output), 0);
    usr::write_str("n6: DONE checks=");
    usr::write_num(static_cast<u64>(checks));
    usr::write_str(" fails=");
    usr::write_num(static_cast<u64>(failures));
    usr::write_str("\n");
    return failures == 0 ? 0 : 1;
}
} // namespace

extern "C" void _start(long argc, char** argv, char** env) noexcept
{
    const int code = argc == 0 ? parent() : restricted(argc, argv, env);
    (void)usr::sys1(usr::Nr_exit_group, static_cast<u64>(code));
    for (;;) {}
}
