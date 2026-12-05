/**
 * @brief 通过真实 syscall 验证存储路由、文件身份与目录句柄。
 * @resp 检查改名、删除、同名重建和失败开放的可观察行为。
 * @nonresp 不读取内核槽位，不预设存储后端编号。
 * @onfail 报出失败标签，最终以非零退出。
 */
#include "sys.hpp"

namespace {
constexpr u64 Cwd = static_cast<u64>(-100);
int g_failures = -1;
int g_checks = -1;

u64 address(const void* p) noexcept { return reinterpret_cast<u64>(p); }

void check(bool truth, const char* what) noexcept
{
    ++g_checks;
    if (truth) { return; }
    ++g_failures;
    usr::write_str("n4: FAIL ");
    usr::write_str(what);
    usr::write_str("\n");
}

i64 open(const char* path, u64 flags, u64 parent = Cwd) noexcept
{
    return usr::sys4(usr::Nr_openat, parent, address(path), flags, 0644);
}

void close(i64 fd) noexcept
{
    if (fd >= 0) { (void)usr::sys1(usr::Nr_close, static_cast<u64>(fd)); }
}

i64 unlink(const char* path, u64 flags = 0) noexcept
{
    return usr::sys3(usr::Nr_unlinkat, Cwd, address(path), flags);
}

i64 mkdir(const char* path) noexcept
{
    return usr::sys3(usr::Nr_mkdirat, Cwd, address(path), 0755);
}

bool write_byte(i64 fd, char byte) noexcept
{
    return usr::sys3(usr::Nr_write, static_cast<u64>(fd), address(&byte), 1) == 1;
}

bool reads(i64 fd, char expected) noexcept
{
    char byte = 0;
    return usr::sys3(usr::Nr_lseek, static_cast<u64>(fd), 0, 0) == 0
        && usr::sys3(usr::Nr_read, static_cast<u64>(fd), address(&byte), 1) == 1
        && byte == expected;
}

void check_file_identity() noexcept
{
    const auto fd = open("/n4-old", 66); // O_CREAT | O_RDWR
    check(fd >= 3 && write_byte(fd, 'A'), "seed file");
    check(usr::sys6(usr::Nr_renameat2, Cwd, address("/n4-old"), Cwd, address("/n4-name"), 0, 0) == 0,
          "rename name");
    const auto by_name = open("/n4-name", 0);
    check(by_name >= 3 && reads(by_name, 'A'), "new name can read original");
    check(unlink("/n4-name") == 0 && open("/n4-name", 0) == -2, "unlink removes name");
    u8 stat[128]{};
    check(usr::sys2(usr::Nr_fstat, static_cast<u64>(fd), address(stat)) == 0 && stat[20] == 0,
          "open unlinked file has no name links");
    const auto fresh = open("/n4-name", 66);
    check(fresh >= 3 && write_byte(fresh, 'B'), "recreate name");
    check(reads(fd, 'A') && reads(by_name, 'A'), "both old opens retain original bytes");
    check(write_byte(fd, 'C') && reads(fresh, 'B'), "old fd cannot change replacement");
    close(fd);
    close(by_name);
    close(fresh);
    check(unlink("/n4-name") == 0, "remove replacement");
}

void check_directory_identity() noexcept
{
    check(mkdir("/n4-da") == 0 && mkdir("/n4-db") == 0, "create directories");
    const auto first = open("/n4-da", 0);
    const auto second = open("/n4-db", 0);
    check(first >= 3 && second >= 3, "open directories");
    check(unlink("/n4-da", 0x200) == 0, "remove earlier directory");
    const auto child = open("kept", 66, static_cast<u64>(second));
    check(child >= 3, "later directory fd is stable");
    close(child);
    check(mkdir("/n4-da") == 0, "recreate earlier directory");
    const auto stale = open("stale", 66, static_cast<u64>(first));
    check(stale == -9, "old directory fd cannot create in new directory");
    close(stale);
    close(first);
    close(second);
    (void)unlink("/n4-da/stale");
    (void)unlink("/n4-db/kept");
    (void)unlink("/n4-da", 0x200);
    (void)unlink("/n4-db", 0x200);
}

void check_failed_open() noexcept
{
    const auto fd = open("/n4-keep", 66);
    check(fd >= 3 && write_byte(fd, 'K'), "seed truncation control");
    i64 aliases[32]{};
    for (auto& alias : aliases) { alias = usr::sys1(usr::Nr_dup, static_cast<u64>(fd)); }
    check(open("/n4-keep", 513) == -24, "truncate with full fd table denied");
    check(open("/n4-fail", 66) == -24, "create with full fd table denied");
    for (i64 alias : aliases) { close(alias); }
    const auto absent = open("/n4-fail", 0);
    check(absent == -2, "failed create preserves namespace");
    close(absent);
    check(reads(fd, 'K'), "failed truncate preserves bytes");
    close(fd);
    (void)unlink("/n4-keep");
    (void)unlink("/n4-fail");
}

void check_reuse() noexcept
{
    bool reused = true;
    for (unsigned i = 0; i < 40; ++i) {
        const auto fd = open("/n4-reuse", 66);
        reused = fd >= 3 && write_byte(fd, 'R') && unlink("/n4-reuse") == 0 && reads(fd, 'R');
        close(fd);
        if (!reused) { break; }
    }
    check(reused, "last close recovers detached file capacity");
}

bool send_or_receive(u64 socket, u64 syscall, u32 (&control)[5]) noexcept
{
    char payload = '!';
    const u64 iov[]{address(&payload), 1};
    // 同一 RISC-V ABI 下，name/namelen 留空，随后是 iovec 和辅助数据。
    const u64 header[]{0, 0, address(iov), 1, address(control), sizeof(control), 0};
    return usr::sys3(syscall, socket, address(header), 0) == 1 && payload == '!';
}

void check_queued_file() noexcept
{
    u32 sockets[2]{};
    const auto paired = usr::sys4(usr::Nr_socketpair, 1, 1, 0, address(sockets));
    check(paired == 0, "queued fd socketpair");
    if (paired != 0) { return; }
    const auto origin = open("/n4-queue", 66);
    check(origin >= 3 && write_byte(origin, 'Q'), "seed queued file");
    u32 send[5]{20, 0, 1, 1, static_cast<u32>(origin)};
    const bool queued = send_or_receive(sockets[0], usr::Nr_sendmsg, send);
    check(queued, "file queued with open description");
    close(origin);
    check(unlink("/n4-queue") == 0, "unlink while message owns last reference");
    const auto replacement = open("/n4-queue", 66);
    check(replacement >= 3 && write_byte(replacement, 'X'), "recreate queued file name");
    u32 receive[5]{};
    const bool received = queued && send_or_receive(sockets[1], usr::Nr_recvmsg, receive);
    check(received && receive[0] == 20 && receive[4] >= 3 && reads(receive[4], 'Q'),
          "queued fd still opens original file");
    if (received && receive[4] >= 3) { close(receive[4]); }
    close(replacement);
    close(sockets[0]);
    close(sockets[1]);
    (void)unlink("/n4-queue");
}
void check_archive_route() noexcept
{
    const auto archive = open("/hello.txt", 0);
    check(archive >= 3 && reads(archive, 'h'), "archive file serves original bytes");
    close(archive);
    check(open("/hello.txt", 1) == -30, "archive write open is read-only");
    check(open("/bin/n42", 66) == -30, "archive child create is read-only");
    check(mkdir("/bin/n42") == -30, "archive mkdir is read-only");
    check(unlink("/bin", 0x200) == -30, "archive rmdir is read-only");

    const auto bin = open("/bin", 0x10000);
    check(bin >= 3 && open("n42", 66, static_cast<u64>(bin)) == -30,
          "archive dirfd create is read-only");
    (void)usr::sys2(usr::Nr_cap_rights_limit, static_cast<u64>(bin), 0x03);
    check(bin >= 3 && open("n42", 66, static_cast<u64>(bin)) == -13,
          "missing Create stays distinct from read-only");
    close(bin);
}

void check_unmounted_route() noexcept
{
    check(open("/data", 0) == -19, "unmounted volume root is ENODEV");
    const auto attempted = open("/data", 66);
    check(attempted == -19, "unmounted volume root cannot become a RAM file");
    close(attempted);
    if (attempted >= 3) { (void)unlink("/data"); }
    check(open("//data", 0) == -19, "repeated leading slash still reserves volume");
    check(open("/data/item", 66) == -19, "unmounted volume create is ENODEV");
    check(mkdir("/data/item") == -19, "unmounted volume mkdir is ENODEV");
    check(unlink("/data/item") == -19, "unmounted volume unlink is ENODEV");
    check(usr::sys1(usr::Nr_chdir, address("/data")) == -19, "unmounted volume chdir is ENODEV");
    u8 stat[128]{};
    check(usr::sys4(usr::Nr_newfstatat, Cwd, address("/data/item"), address(stat), 0) == -19,
          "unmounted volume stat is ENODEV");
}

void check_ram_route() noexcept
{
    const auto fd = open("/data-n42", 66);
    check(fd >= 3 && write_byte(fd, 'T'), "near-volume name is writable RAM");
    const auto reopened = open("/data-n42", 0);
    check(reopened >= 3 && reads(reopened, 'T'), "near-volume name reopens");
    close(reopened);
    check(usr::sys6(usr::Nr_renameat2, Cwd, address("/data-n42"), Cwd,
                    address("/hello.txt"), 0, 0) == -30 && reads(fd, 'T'),
          "archive rename target rejects change");
    check(usr::sys6(usr::Nr_renameat2, Cwd, address("/data-n42"), Cwd,
                    address("/bin/n42"), 0, 0) == -18,
          "cross-directory rename is EXDEV");
    check(usr::sys6(usr::Nr_renameat2, Cwd, address("/data-n42"), Cwd,
                    address("/data/n42"), 0, 0) == -19,
          "rename into unmounted volume is ENODEV");
    close(fd);
    check(unlink("/data-n42") == 0, "near-volume name is removed");
}
void check_file_sync() noexcept
{
    const auto fd = open("/n43", 66);
    check(fd >= 3 && write_byte(fd, 'S'), "fsync file seed");
    const auto alias = usr::sys1(usr::Nr_dup, static_cast<u64>(fd));
    check(alias >= 3 && usr::sys2(usr::Nr_cap_rights_limit, static_cast<u64>(alias), 1) == 0,
          "fsync narrow one duplicate");
    check(usr::sys1(usr::Nr_fsync, static_cast<u64>(alias)) == -9, "fsync honors narrowed file rights");
    check(usr::sys1(usr::Nr_fsync, static_cast<u64>(fd)) == -95 && reads(fd, 'S'),
          "fsync writable RAM reports no persistence and preserves bytes");
    check(unlink("/n43") == 0 && usr::sys1(usr::Nr_fsync, static_cast<u64>(fd)) == -95,
          "fsync detached but held RAM file keeps its backend");
    close(alias);
    close(fd);
    check(usr::sys1(usr::Nr_fsync, static_cast<u64>(fd)) == -9, "fsync closed fd is EBADF");
    const auto archive = open("/hello.txt", 0);
    check(archive >= 3 && usr::sys1(usr::Nr_fsync, static_cast<u64>(archive)) == -9,
          "fsync read-only file fd lacks Write");
    close(archive);
}

void check_directory_sync() noexcept
{
    check(mkdir("/n43-dir") == 0, "fsync directory seed");
    const auto dir = open("/n43-dir", 0x10000);
    check(dir >= 3 && usr::sys1(usr::Nr_fsync, static_cast<u64>(dir)) == -95,
          "fsync RAM directory reports no persistence");
    const auto alias = usr::sys1(usr::Nr_dup, static_cast<u64>(dir));
    check(alias >= 3 && usr::sys2(usr::Nr_cap_rights_limit, static_cast<u64>(alias), 3) == 0
          && usr::sys1(usr::Nr_fsync, static_cast<u64>(alias)) == -9,
          "fsync honors narrowed directory rights");
    check(unlink("/n43-dir", 0x200) == 0 && usr::sys1(usr::Nr_fsync, static_cast<u64>(dir)) == -9,
          "fsync stale directory fd is EBADF");
    close(alias);
    close(dir);
    const auto bin = open("/bin", 0x10000);
    check(bin >= 3 && usr::sys1(usr::Nr_fsync, static_cast<u64>(bin)) == -95,
          "fsync archive directory reports no sync backend");
    close(bin);
    check(usr::sys1(usr::Nr_fsync, 1) == -22, "fsync console is EINVAL");
}
} // namespace

extern "C" void _start(long, char**) noexcept
{
    g_checks = 0;
    g_failures = 0;
    check_file_identity();
    check_directory_identity();
    check_failed_open();
    check_queued_file();
    check_reuse();
    check_archive_route();
    check_unmounted_route();
    check_ram_route();
    check_file_sync();
    check_directory_sync();
    usr::write_str("n4: DONE checks=");
    usr::write_num(static_cast<u64>(g_checks));
    usr::write_str(" fails=");
    usr::write_num(static_cast<u64>(g_failures));
    usr::write_str("\n");
    (void)usr::sys1(usr::Nr_exit_group, g_failures == 0 ? 0 : 1);
    for (;;) {}
}
