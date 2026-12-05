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

i64 mkdir(const char* path) noexcept
{
    return usr::sys3(usr::Nr_mkdirat, Cwd, arg(path), 0755);
}

i64 remove(const char* path, u64 flags = 0) noexcept
{
    return usr::sys3(usr::Nr_unlinkat, Cwd, arg(path), flags);
}

i64 move(const char* from, const char* to) noexcept
{
    return usr::sys6(usr::Nr_renameat2, Cwd, arg(from), Cwd, arg(to), 0, 0);
}

bool bytes(i64 fd, const char* expected) noexcept
{
    if (fd < 3 || usr::sys3(usr::Nr_lseek, static_cast<u64>(fd), 0, 0) != 0) { return false; }
    char buf[24]{};
    const auto n = usr::sys3(usr::Nr_read, static_cast<u64>(fd), arg(buf), sizeof(buf)-1);
    return n >= 0 && eq(buf, expected);
}

bool path_bytes(const char* path, const char* expected) noexcept
{
    const auto fd = open(path, 0);
    const bool ok = bytes(fd, expected);
    close(fd);
    return ok;
}

bool sync_dir(const char* path) noexcept
{
    const auto fd = open(path, Directory);
    const bool ok = fd >= 3 && sync(fd) == 0;
    close(fd);
    return ok;
}

bool append_twice(const char* path) noexcept
{
    constexpr u64 Append = 0x400;
    constexpr u64 Read_write = 2;
    const auto a = open(path, Append | Read_write);
    const auto b = open(path, Append | Read_write);
    const auto copy = usr::sys1(usr::Nr_dup, static_cast<u64>(a));
    const bool ok = a >= 3 && b >= 3 && copy >= 3
        && usr::sys3(usr::Nr_lseek, static_cast<u64>(a), 0, 0) == 0
        && usr::sys3(usr::Nr_lseek, static_cast<u64>(b), 0, 0) == 0
        && put(copy, "1", 1) && put(b, "2", 1) && bytes(a, "base12") && sync(copy) == 0;
    close(copy);
    close(b);
    close(a);
    return ok;
}

bool unlink_open() noexcept
{
    constexpr auto path = "/data/src/victim";
    const auto old = open(path, 0x42);
    if (!put(old, "old", 3) || sync(old) != 0 || !sync_dir("/data/src")) { return false; }
    if (remove(path) != 0 || open(path, 0) != -2) { return false; }
    const auto fresh = open(path, 0x42);
    alignas(8) u8 stat[128]{};
    const bool ok = put(fresh, "new", 3) && bytes(old, "old") && bytes(fresh, "new")
        && usr::sys2(usr::Nr_fstat, static_cast<u64>(old), arg(stat)) == 0 && stat[20] == 0
        && sync(fresh) == 0 && sync_dir("/data/src");
    close(fresh);
    close(old);
    return ok;
}

bool stale_directory() noexcept
{
    constexpr auto path = "/data/tmp";
    if (mkdir(path) != 0) { return false; }
    const auto stale = open(path, Directory);
    if (stale < 3 || remove(path, 0x200) != 0 || mkdir(path) != 0) { return false; }
    const bool ok = open("escape", Create_write, static_cast<u64>(stale)) == -9 && sync(stale) == -9;
    close(stale);
    return ok && remove(path, 0x200) == 0;
}

bool seed_tree() noexcept
{
    if (mkdir("/data/src") != 0 || mkdir("/data/dst") != 0 || mkdir("/data/dst/sub") != 0) { return false; }
    if (!stage_file("/data/src/old", "base", 4, static_cast<i64>(Cwd), false)
        || !append_twice("/data/src/old") || !sync_dir("/data/src")) { return false; }
    return stage_file("/data/dst/sub/leaf", "deep", 4, static_cast<i64>(Cwd), true)
        && sync_dir("/data/dst/sub") && sync_dir("/data/dst") && sync_dir("/data");
}

bool tree_write() noexcept
{
    if (!seed_tree() || !unlink_open() || !stale_directory()) { return false; }
    if (remove("/data/src", 0x200) != -39 || remove("/data", 0x200) != -16) { return false; }
    if (move("/data/src/old", "/data/src/victim") != -17
        || move("/data/src/old", "/outside") != -18) { return false; }
    if (move("/data/src/old", "/data/src/within") != 0 || !sync_dir("/data/src")) { return false; }
    if (move("/data/src/within", "/data/dst/final") != 0 || !path_bytes("/data/dst/final", "base12")) {
        return false;
    }
    const auto dst = open("/data/dst", Directory);
    const bool pending = dst >= 3 && sync(dst) == -11;
    close(dst);
    // The source is still linked on disk. A restart must still show the old name.
    return pending;
}

bool tree_finish() noexcept
{
    if (!path_bytes("/data/src/within", "base12") || open("/data/dst/final", 0) != -2) { return false; }
    if (!path_bytes("/data/src/victim", "new") || remove("/data/src/victim") != 0
        || move("/data/src/within", "/data/dst/final") != 0) { return false; }
    return sync_dir("/data/src") && sync_dir("/data/dst")
        && remove("/data/src", 0x200) == 0 && sync_dir("/data");
}

bool tree_read() noexcept
{
    return path_bytes("/data/dst/final", "base12") && path_bytes("/data/dst/sub/leaf", "deep")
        && open("/data/src", Directory) == -2 && open("/data/tmp", Directory) == -2;
}

bool tree_space() noexcept
{
    constexpr auto name = "/data/hold";
    const auto held = open(name, Create_write);
    if (held < 3) { return false; }
    char path[] = "/data/f00";
    for (unsigned i = 0; i < 30; ++i) {
        path[7] = static_cast<char>('0' + i / 10);
        path[8] = static_cast<char>('0' + i % 10);
        const auto fd = open(path, Create_write);
        if (fd < 3) { return false; }
        close(fd);
    }
    constexpr auto extra = "/data/extra";
    if (open(extra, Create_write) != -28 || remove(name) != 0 || open(extra, Create_write) != -28) {
        return false;
    }
    close(held);
    const auto file = open(extra, Create_write);
    if (file < 3 || usr::sys3(usr::Nr_lseek, static_cast<u64>(file), 16384, 0) != 16384
        || usr::sys3(usr::Nr_write, static_cast<u64>(file), arg("x"), 1) != -27) { return false; }
    close(file);
    if (!sync_dir("/data") || remove("/data/f00") != 0 || open(name, Create_write) != -28
        || !sync_dir("/data")) { return false; }
    const auto recovered = open(name, Create_write);
    close(recovered);
    return recovered >= 3;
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
        else if (eq(argv[1], "tree-write")) { ok = tree_write(); }
        else if (eq(argv[1], "tree-finish")) { ok = tree_finish(); }
        else if (eq(argv[1], "tree-read")) { ok = tree_read(); }
        else if (eq(argv[1], "tree-space")) { ok = tree_space(); }
    }
    usr::write_str(ok ? "n52: OK\n" : "n52: FAIL\n");
    (void)usr::sys1(usr::Nr_exit_group, ok ? 0 : 1);
    for (;;) {}
}
