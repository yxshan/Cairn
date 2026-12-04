/**
 * @brief 打开文件描述的用户态回归：独立打开、dup、fork 与能力转交。
 * @resp 验证偏移共享和句柄关闭的可观察行为，输出逐条结果及汇总退出码。
 * @nonresp 不读取内核表，不假定打开文件描述的编号或存储位置。
 * @onfail 任一判据失败即增加失败数，最终以非零状态退出。
 */
#include "sys.hpp"

namespace {

int g_checks = -1;
int g_fails = -1;
constexpr char Fixture_path[] = "/n1-ofd";
constexpr char Fixture_data[] = "abcdefghijklmnop";

void text(const char* s) noexcept
{
    u64 n = 0;
    while (s[n] != 0) { ++n; }
    (void)usr::sys3(usr::Nr_write, 2, reinterpret_cast<u64>(s), n);
}

void number(i64 value) noexcept
{
    char out[24]{};
    char reverse[24]{};
    unsigned n = 0;
    unsigned count = 0;
    u64 v = value < 0 ? static_cast<u64>(-(value + 1)) + 1 : static_cast<u64>(value);
    if (value < 0) { out[n++] = '-'; }
    do { reverse[count++] = static_cast<char>('0' + v % 10); v /= 10; } while (v != 0);
    while (count != 0) { out[n++] = reverse[--count]; }
    (void)usr::sys3(usr::Nr_write, 2, reinterpret_cast<u64>(out), n);
}

void check(const char* name, bool ok, i64 observed) noexcept
{
    ++g_checks;
    if (!ok) { ++g_fails; }
    text("n1: "); text(name); text(" = "); number(observed);
    text(ok ? " OK\n" : " FAIL\n");
}

void close_fd(i64 fd) noexcept
{
    if (fd >= 0) { (void)usr::sys1(usr::Nr_close, static_cast<u64>(fd)); }
}

[[noreturn]] void exit_process(i64 status) noexcept
{
    (void)usr::sys1(usr::Nr_exit_group, static_cast<u64>(status));
    for (;;) { }
}

i64 open_file(u64 flags) noexcept
{
    return usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                     reinterpret_cast<u64>(Fixture_path), flags, 0o644);
}

i64 seek(i64 fd, u64 offset) noexcept
{
    return usr::sys3(usr::Nr_lseek, static_cast<u64>(fd), offset, 0);
}

// @brief 返回一个字节或负 errno；短读/EOF 用 256 区分，避免把零字节当错误。
i64 read_byte(i64 fd) noexcept
{
    u8 byte = 0;
    const i64 n = usr::sys3(usr::Nr_read, static_cast<u64>(fd),
                            reinterpret_cast<u64>(&byte), 1);
    return n == 1 ? static_cast<i64>(byte) : (n < 0 ? n : 256);
}

i64 write_byte(i64 fd, char byte) noexcept
{
    return usr::sys3(usr::Nr_write, static_cast<u64>(fd),
                     reinterpret_cast<u64>(&byte), 1);
}

i64 create_fixture() noexcept
{
    const i64 fd = open_file(0x40 | 0x200 | 2);
    if (fd < 0) { return fd; }
    const i64 n = usr::sys3(usr::Nr_write, static_cast<u64>(fd),
                            reinterpret_cast<u64>(Fixture_data), sizeof(Fixture_data) - 1);
    if (n == 16 && seek(fd, 0) == 0) { return fd; }
    close_fd(fd);
    return -5;
}

void check_dup_and_open() noexcept
{
    const i64 fd = create_fixture();
    check("dup fixture", fd >= 3, fd);
    if (fd < 3) { return; }
    const i64 alias = usr::sys1(usr::Nr_dup, static_cast<u64>(fd));
    const i64 independent = open_file(0);
    check("dup descriptor", alias >= 3, alias);
    check("independent open", independent >= 3, independent);
    const i64 a = read_byte(fd);
    const i64 b = alias >= 3 ? read_byte(alias) : alias;
    const i64 own = independent >= 3 ? read_byte(independent) : independent;
    check("first read a", a == 'a', a);
    check("dup shares read offset b", b == 'b', b);
    check("independent open starts at a", own == 'a', own);
    const i64 moved = alias >= 3 ? seek(alias, 4) : alias;
    check("dup seek to 4", moved == 4, moved);
    const i64 shared = read_byte(fd);
    check("dup seek moves source to e", shared == 'e', shared);
    close_fd(fd);
    const i64 survivor = alias >= 3 ? read_byte(alias) : alias;
    check("dup survives source close at f", survivor == 'f', survivor);
    close_fd(alias);
    close_fd(independent);
}

struct Fork_channels {
    u32 command[2]{};
    u32 reply[2]{};
};

bool open_channels(Fork_channels& channels) noexcept
{
    const i64 a = usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(channels.command), 0);
    if (a != 0) { return false; }
    const i64 b = usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(channels.reply), 0);
    if (b == 0) { return true; }
    close_fd(channels.command[0]); close_fd(channels.command[1]);
    return false;
}

[[noreturn]] void fork_reader(i64 fd, const Fork_channels& channels) noexcept
{
    close_fd(channels.command[1]); close_fd(channels.reply[0]);
    bool ok = read_byte(channels.command[0]) == '1';
    const i64 first = read_byte(fd);
    ok = ok && first == 'b';
    ok = write_byte(channels.reply[1], static_cast<char>(first)) == 1 && ok;
    ok = read_byte(channels.command[0]) == '2' && ok;
    ok = seek(fd, 5) == 5 && ok;
    const i64 second = read_byte(fd);
    ok = second == 'f' && ok;
    ok = write_byte(channels.reply[1], static_cast<char>(second)) == 1 && ok;
    close_fd(fd); close_fd(channels.command[0]); close_fd(channels.reply[1]);
    exit_process(ok ? 0 : 1);
}

void parent_reads(i64 fd, const Fork_channels& channels) noexcept
{
    close_fd(channels.command[0]); close_fd(channels.reply[1]);
    const i64 first = read_byte(fd);
    check("fork parent first read a", first == 'a', first);
    const i64 first_command = write_byte(channels.command[1], '1');
    check("fork first command", first_command == 1, first_command);
    const i64 child = read_byte(channels.reply[0]);
    check("fork child observes parent offset b", child == 'b', child);
    const i64 next = read_byte(fd);
    check("fork parent observes child read c", next == 'c', next);
    const i64 second_command = write_byte(channels.command[1], '2');
    check("fork second command", second_command == 1, second_command);
    const i64 moved = read_byte(channels.reply[0]);
    check("fork child seek reads f", moved == 'f', moved);
    const i64 final = read_byte(fd);
    check("fork parent observes child seek g", final == 'g', final);
    close_fd(channels.command[1]); close_fd(channels.reply[0]);
}

void check_fork_offset() noexcept
{
    const i64 fd = create_fixture();
    check("fork fixture", fd >= 3, fd);
    if (fd < 3) { return; }
    Fork_channels channels{};
    const bool ready = open_channels(channels);
    check("fork handshake pipes", ready, ready ? 1 : 0);
    if (!ready) { close_fd(fd); return; }
    const i64 child = usr::sys0(usr::Nr_clone);
    if (child == 0) { fork_reader(fd, channels); }
    check("fork child created", child > 0, child);
    if (child > 0) {
        parent_reads(fd, channels);
        u64 status = 0xFFFF;
        const i64 waited = usr::sys4(usr::Nr_wait4, static_cast<u64>(child),
                                     reinterpret_cast<u64>(&status), 0, 0);
        check("fork child successful exit", waited == child && status == 0,
              static_cast<i64>(status));
    } else {
        close_fd(channels.command[0]); close_fd(channels.command[1]);
        close_fd(channels.reply[0]); close_fd(channels.reply[1]);
    }
    close_fd(fd);
}

struct Iovec { u64 base = 0; u64 length = 0; };
struct Message_header {
    u64 name = 0; u32 name_length = 0; u32 padding = 0;
    u64 iov = 0; u64 iov_count = 0;
    u64 control = 0; u64 control_length = 0;
    u32 flags = 0; u32 padding2 = 0;
};
static_assert(sizeof(Iovec) == 16);
static_assert(sizeof(Message_header) == 56);

void put32(u8* bytes, u32 value) noexcept
{
    for (unsigned i = 0; i < 4; ++i) { bytes[i] = static_cast<u8>(value >> (i * 8)); }
}

u32 get32(const u8* bytes) noexcept
{
    u32 value = 0;
    for (unsigned i = 0; i < 4; ++i) { value |= static_cast<u32>(bytes[i]) << (i * 8); }
    return value;
}

i64 send_fd(u32 socket, i64 fd) noexcept
{
    u8 control[20]{};
    put32(control, 20); put32(control + 8, 1); put32(control + 12, 1);
    put32(control + 16, static_cast<u32>(fd));
    char payload = '!';
    Iovec iov{reinterpret_cast<u64>(&payload), 1};
    Message_header header{};
    header.iov = reinterpret_cast<u64>(&iov); header.iov_count = 1;
    header.control = reinterpret_cast<u64>(control); header.control_length = sizeof(control);
    return usr::sys3(usr::Nr_sendmsg, socket, reinterpret_cast<u64>(&header), 0);
}

i64 receive_fd(u32 socket) noexcept
{
    u8 control[20]{};
    char payload = 0;
    Iovec iov{reinterpret_cast<u64>(&payload), 1};
    Message_header header{};
    header.iov = reinterpret_cast<u64>(&iov); header.iov_count = 1;
    header.control = reinterpret_cast<u64>(control); header.control_length = sizeof(control);
    const i64 count = usr::sys3(usr::Nr_recvmsg, socket, reinterpret_cast<u64>(&header), 0);
    if (count != 1 || payload != '!' || get32(control) != 20 ||
        get32(control + 8) != 1 || get32(control + 12) != 1) {
        return count < 0 ? count : -5;
    }
    const u32 fd = get32(control + 16);
    return fd >= 3 ? static_cast<i64>(fd) : -5;
}

void check_scm_offset() noexcept
{
    const i64 fd = create_fixture();
    check("scm fixture", fd >= 3, fd);
    if (fd < 3) { return; }
    u32 sockets[2]{};
    const i64 paired = usr::sys4(usr::Nr_socketpair, 1, 1, 0, reinterpret_cast<u64>(sockets));
    check("scm socketpair", paired == 0, paired);
    if (paired != 0) { close_fd(fd); return; }
    const i64 source_seek = seek(fd, 3);
    check("scm source seek to 3", source_seek == 3, source_seek);
    const i64 sent = send_fd(sockets[0], fd);
    check("scm send one byte and fd", sent == 1, sent);
    const i64 received = sent == 1 ? receive_fd(sockets[1]) : -1;
    check("scm received descriptor", received >= 3, received);
    const i64 first = received >= 3 ? read_byte(received) : received;
    check("scm starts at source offset d", first == 'd', first);
    const i64 next = read_byte(fd);
    check("scm read advances source to e", next == 'e', next);
    const i64 moved = received >= 3 ? seek(received, 7) : received;
    check("scm receiver seek to 7", moved == 7, moved);
    const i64 final = read_byte(fd);
    check("scm seek moves source to h", final == 'h', final);
    close_fd(received); close_fd(fd); close_fd(sockets[0]); close_fd(sockets[1]);
}

void check_scm_queued_close() noexcept
{
    const i64 fd = create_fixture();
    check("queued fixture", fd >= 3, fd);
    if (fd < 3) { return; }
    u32 sockets[2]{};
    const i64 paired = usr::sys4(usr::Nr_socketpair, 1, 1, 0, reinterpret_cast<u64>(sockets));
    check("queued socketpair", paired == 0, paired);
    if (paired != 0) { close_fd(fd); return; }
    const i64 moved = seek(fd, 5);
    check("queued source seek to 5", moved == 5, moved);
    const i64 sent = send_fd(sockets[0], fd);
    check("queued send", sent == 1, sent);
    close_fd(fd);
    // 重新打开会复用空闲 fd 和可能空闲的描述槽；它不得覆盖排队消息仍持有的状态。
    const i64 independent = open_file(0);
    check("queued independent reopen", independent >= 3, independent);
    const i64 received = sent == 1 ? receive_fd(sockets[1]) : -1;
    check("queued received descriptor", received >= 3, received);
    const i64 byte = received >= 3 ? read_byte(received) : received;
    check("queued descriptor survives source close at f", byte == 'f', byte);
    const i64 own = independent >= 3 ? read_byte(independent) : independent;
    check("queued independent open remains at a", own == 'a', own);
    close_fd(received); close_fd(independent); close_fd(sockets[0]); close_fd(sockets[1]);
}

void check_scm_rights() noexcept
{
    const i64 fd = create_fixture();
    check("rights fixture", fd >= 3, fd);
    if (fd < 3) { return; }
    u32 sockets[2]{};
    const i64 paired = usr::sys4(usr::Nr_socketpair, 1, 1, 0, reinterpret_cast<u64>(sockets));
    check("rights socketpair", paired == 0, paired);
    if (paired != 0) { close_fd(fd); return; }
    const i64 sent = send_fd(sockets[0], fd);
    check("rights send", sent == 1, sent);
    const i64 received = sent == 1 ? receive_fd(sockets[1]) : -1;
    check("rights received descriptor", received >= 3, received);
    const i64 mask = usr::sys1(usr::Nr_cap_rights_get, static_cast<u64>(fd));
    check("rights source mask", mask >= 0, mask);
    // 只删除 File::Write/Truncate，保留读、定位和全部通用位，尤其是 Transfer。
    const u64 limited = static_cast<u64>(mask) & ~static_cast<u64>(16 | 32);
    const i64 narrowed = mask >= 0 ? usr::sys2(usr::Nr_cap_rights_limit,
                                              static_cast<u64>(fd), limited) : mask;
    check("rights source narrowed", narrowed == 0, narrowed);
    const i64 denied = write_byte(fd, 'X');
    check("rights source write denied", denied == -9, denied);
    const i64 granted = received >= 3 ? write_byte(received, 'Z') : received;
    check("rights receiver write retained", granted == 1, granted);
    const i64 shared = read_byte(fd);
    check("rights independent grant still shares offset b", shared == 'b', shared);
    close_fd(received); close_fd(fd); close_fd(sockets[0]); close_fd(sockets[1]);
}

bool transfer_round(u32 send_socket, u32 receive_socket) noexcept
{
    const i64 source = open_file(0);
    if (source < 3) { return false; }
    const bool ready = seek(source, 5) == 5;
    const i64 sent = ready ? send_fd(send_socket, source) : -1;
    close_fd(source);
    if (sent != 1) { return false; }
    const i64 received = receive_fd(receive_socket);
    const bool ok = received >= 3 && read_byte(received) == 'f';
    close_fd(received);
    return ok;
}

void check_scm_reuse() noexcept
{
    const i64 fixture = create_fixture();
    check("reuse fixture", fixture >= 3, fixture);
    if (fixture < 3) { return; }
    close_fd(fixture);
    u32 sockets[2]{};
    const i64 paired = usr::sys4(usr::Nr_socketpair, 1, 1, 0, reinterpret_cast<u64>(sockets));
    check("reuse socketpair", paired == 0, paired);
    if (paired != 0) { return; }
    unsigned completed = 0;
    while (completed < 1024 && transfer_round(sockets[0], sockets[1])) { ++completed; }
    check("reuse 1024 queued transfer-close rounds", completed == 1024, completed);
    close_fd(sockets[0]); close_fd(sockets[1]);
    // 循环之后另测一次 dup，避免仅靠 send/recv 成功却已经降级为私有偏移。
    const i64 source = open_file(0);
    const i64 alias = source >= 3 ? usr::sys1(usr::Nr_dup, static_cast<u64>(source)) : -1;
    const i64 first = source >= 3 ? read_byte(source) : source;
    const i64 second = alias >= 3 ? read_byte(alias) : alias;
    check("reuse later open reads a", first == 'a', first);
    check("reuse later dup still shares b", second == 'b', second);
    close_fd(alias); close_fd(source);
}

i64 receive_without_control(u32 socket) noexcept
{
    char payload = 0;
    Iovec iov{reinterpret_cast<u64>(&payload), 1};
    Message_header header{};
    header.iov = reinterpret_cast<u64>(&iov); header.iov_count = 1;
    const i64 count = usr::sys3(usr::Nr_recvmsg, socket, reinterpret_cast<u64>(&header), 0);
    return count == 1 && payload == '!' ? 1 : (count < 0 ? count : -5);
}

bool discard_round(bool destroy_queue) noexcept
{
    u32 sockets[2]{};
    const i64 paired = usr::sys4(usr::Nr_socketpair, 1, 1, 0, reinterpret_cast<u64>(sockets));
    if (paired != 0) { return false; }
    const i64 source = open_file(0);
    const i64 sent = source >= 3 ? send_fd(sockets[0], source) : source;
    close_fd(source);
    bool ok = sent == 1;
    if (ok && !destroy_queue) { ok = receive_without_control(sockets[1]) == 1; }
    // 无控制缓冲时接收应丢弃附件；另一条路径直接销毁仍装着附件的队列。
    close_fd(sockets[0]); close_fd(sockets[1]);
    return ok;
}

void check_discard_survivor(bool destroy_queue) noexcept
{
    const i64 source = open_file(0);
    const i64 alias = source >= 3 ? usr::sys1(usr::Nr_dup, static_cast<u64>(source)) : -1;
    const i64 first = source >= 3 ? read_byte(source) : source;
    const i64 second = alias >= 3 ? read_byte(alias) : alias;
    check(destroy_queue ? "discard queue-close later open a" : "discard no-control later open a",
          first == 'a', first);
    check(destroy_queue ? "discard queue-close later dup b" : "discard no-control later dup b",
          second == 'b', second);
    close_fd(alias); close_fd(source);
}

void check_scm_discard(bool destroy_queue) noexcept
{
    const i64 fixture = create_fixture();
    check(destroy_queue ? "discard queue-close fixture" : "discard no-control fixture",
          fixture >= 3, fixture);
    if (fixture < 3) { return; }
    close_fd(fixture);
    unsigned completed = 0;
    while (completed < 1024 && discard_round(destroy_queue)) { ++completed; }
    check(destroy_queue ? "discard queue-close 1024 rounds" : "discard no-control 1024 rounds",
          completed == 1024, completed);
    check_discard_survivor(destroy_queue);
}

} // namespace

extern "C" void _start(long argc, char** argv) noexcept
{
    (void)argc; (void)argv;
    g_checks = 0; g_fails = 0;
    check_dup_and_open();
    check_fork_offset();
    check_scm_offset();
    check_scm_queued_close();
    check_scm_rights();
    check_scm_reuse();
    check_scm_discard(false);
    check_scm_discard(true);
    (void)usr::sys3(usr::Nr_unlinkat, static_cast<u64>(-100),
                    reinterpret_cast<u64>(Fixture_path), 0);
    text("n1: DONE checks="); number(g_checks); text(" fails="); number(g_fails); text("\n");
    exit_process(g_fails == 0 ? 0 : 1);
}
