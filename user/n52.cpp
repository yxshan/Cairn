/**
 * @brief 通过用户态文件和目录句柄验证首版持久卷。
 * @resp 以相同的文件名和长度跨两次启动验证提交范围。
 * @nonresp 盘面构造及故障注入由宿主验收入口处理。
 * @onfail 任一阶段失败以非零状态退出。
 */
#include "sys.hpp"

namespace {

constexpr u64 Cwd = static_cast<u64>(-100);
constexpr u64 Create_write = 0x41;
constexpr u64 Directory = 0x10000;
constexpr char Saved[] = "durable file\n";
constexpr char Volatile[] = "changed file\n";
static_assert(sizeof(Saved) == sizeof(Volatile));

u64 arg(const void* p) noexcept { return reinterpret_cast<u64>(p); }

i64 open(const char* path, u64 flags, u64 parent = Cwd) noexcept
{
    return usr::sys4(usr::Nr_openat, parent, arg(path), flags, 0644);
}

bool eq(const char* a, const char* b) noexcept
{
    for (u64 i = 0; a[i] == b[i]; ++i) {
        if (a[i] == 0) { return true; }
    }
    return false;
}

bool put(i64 fd, const char* text, u64 size) noexcept
{
    return fd >= 3 && usr::sys3(usr::Nr_write, static_cast<u64>(fd), arg(text), size)
        == static_cast<i64>(size);
}

i64 sync(i64 fd) noexcept { return usr::sys1(usr::Nr_fsync, static_cast<u64>(fd)); }

void close(i64 fd) noexcept
{
    if (fd >= 3) { (void)usr::sys1(usr::Nr_close, static_cast<u64>(fd)); }
}

bool stage_file(const char* name, const char* content, u64 size, i64 parent, bool commit) noexcept
{
    const auto fd = open(name, Create_write, static_cast<u64>(parent));
    const bool ok = put(fd, content, size) && (!commit || sync(fd) == 0);
    close(fd);
    return ok;
}

bool prepare() noexcept
{
    const auto dir = open("/data", Directory);
    if (dir < 3) { return false; }
    const bool named = stage_file("saved", Saved, sizeof(Saved)-1, dir, true)
        && stage_file("directory-only", "unsynced", 8, dir, false)
        && sync(dir) == 0;
    const auto saved = open("saved", 1, static_cast<u64>(dir));
    const bool change = put(saved, Volatile, sizeof(Volatile)-1);
    close(saved);
    const bool hidden = stage_file("file-only", "hidden", 6, dir, true);
    close(dir);
    return named && change && hidden;
}

bool verify_saved(i64 dir) noexcept
{
    const auto fd = open("saved", 0, static_cast<u64>(dir));
    char text[sizeof(Saved)]{};
    const auto count = usr::sys3(usr::Nr_read, static_cast<u64>(fd), arg(text), sizeof(text));
    alignas(8) u8 stat[128]{};
    const auto ok_stat = usr::sys2(usr::Nr_fstat, static_cast<u64>(fd), arg(stat));
    close(fd);
    return count == static_cast<i64>(sizeof(Saved)-1) && eq(text,Saved)
        && ok_stat == 0 && stat[48] == sizeof(Saved)-1;
}

bool check_restart() noexcept
{
    const auto dir = open("/data", Directory);
    if (dir < 3) { return false; }
    const auto empty = open("directory-only", 0, static_cast<u64>(dir));
    char byte = 0;
    const bool empty_ok = empty >= 3 && usr::sys3(usr::Nr_read, static_cast<u64>(empty), arg(&byte), 1) == 0;
    const bool hidden = open("file-only", 0, static_cast<u64>(dir)) == -2;
    const bool ok = verify_saved(dir) && empty_ok && hidden;
    close(empty);
    close(dir);
    return ok;
}

bool check_error() noexcept
{
    const auto fd = open("/data/fault", Create_write);
    const bool ok = put(fd, "error", 5) && sync(fd) == -5 && sync(fd) == -5
        && usr::sys3(usr::Nr_write, static_cast<u64>(fd), arg("x"), 1) == -5;
    close(fd);
    return ok;
}

} // namespace

extern "C" void _start(long argc, char** argv) noexcept
{
    bool ok = false;
    if (argc == 2) {
        if (eq(argv[1], "prepare")) { ok = prepare(); }
        else if (eq(argv[1], "read")) { ok = check_restart(); }
        else if (eq(argv[1], "reject")) { ok = open("/data", Directory) == -19; }
        else if (eq(argv[1], "io-error")) { ok = check_error(); }
    }
    usr::write_str(ok ? "n52: OK\n" : "n52: FAIL\n");
    (void)usr::sys1(usr::Nr_exit_group, ok ? 0 : 1);
    for (;;) {}
}
