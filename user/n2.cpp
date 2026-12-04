/**
 * @brief 等待协议的用户态回归：管道、时钟与取消。
 * @resp 验证等待及唤醒的可观察行为，输出逐条结果及汇总退出码。
 * @nonresp 不读取内核表，不假定打开文件描述的编号或存储位置。
 * @onfail 任一判据失败即增加失败数，最终以非零状态退出。
 */
#include "sys.hpp"

namespace {

int g_checks = -1;
int g_fails = -1;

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
    text("n2: "); text(name); text(" = "); number(observed);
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

void check_empty_poll() noexcept
{
    int fds[2]{};
    const i64 made = usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(fds), 0);
    check("pipe fixture", made == 0, made);
    if (made != 0) { return; }
    struct Poll { int fd; unsigned short events; unsigned short revents; };
    Poll p{fds[0], 1, 0};
    u64 zero[2]{};
    const i64 ready = usr::sys6(73, reinterpret_cast<u64>(&p), 1,
                                reinterpret_cast<u64>(zero), 0, 0, 0);
    check("empty pipe zero poll", ready == 0 && p.revents == 0, ready);
    close_fd(fds[0]); close_fd(fds[1]);
}

u64 now() noexcept
{
    u64 ts[2]{};
    (void)usr::sys2(usr::Nr_clock_gettime, 1, reinterpret_cast<u64>(ts));
    return ts[0] * 1'000'000'000ull + ts[1];
}

void check_timeout() noexcept
{
    u64 timeout[2]{0, 50'000'000};
    const u64 start = now();
    const i64 r = usr::sys6(usr::Nr_ppoll, 0, 0, reinterpret_cast<u64>(timeout), 0, 0, 0);
    const u64 elapsed = now() - start;
    check("poll timeout result", r == 0, r);
    check("poll timeout elapsed", elapsed >= 50'000'000 && elapsed < 2'000'000'000, elapsed);
}

struct Poll { int fd; unsigned short events; unsigned short revents; };

i64 poll_one(Poll& p, u64* timeout) noexcept
{
    return usr::sys6(usr::Nr_ppoll, reinterpret_cast<u64>(&p), 1,
                      reinterpret_cast<u64>(timeout), 0, 0, 0);
}
i64 sleep_ns(u64 ns, u64* rem = nullptr) noexcept
{
    u64 duration[2]{ns / 1'000'000'000ull, ns % 1'000'000'000ull};
    return usr::sys2(usr::Nr_nanosleep, reinterpret_cast<u64>(duration), reinterpret_cast<u64>(rem));
}
i64 wait_child(i64 kid) noexcept
{
    unsigned status = 65535;
    const i64 r = usr::sys4(usr::Nr_wait4, static_cast<u64>(kid), reinterpret_cast<u64>(&status), 0, 0);
    return kid > 0 && r == kid ? status : -1;
}
i64 read_byte(int fd) noexcept
{
    unsigned char byte = 0;
    const i64 r = usr::sys3(usr::Nr_read, fd, reinterpret_cast<u64>(&byte), 1);
    return r == 1 ? byte : (r == 0 ? 256 : r);
}
i64 write_byte(int fd, char byte) noexcept
{
    return usr::sys3(usr::Nr_write, fd, reinterpret_cast<u64>(&byte), 1);
}

void check_slow_pipe(bool use_poll, bool send_data) noexcept
{
    int fds[2]{}, ack[2]{};
    const i64 made = usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(fds), 0);
    const i64 ack_made = usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(ack), 0);
    check("slow fixture", made == 0 && ack_made == 0, made);
    if (made != 0) { return; }
    const i64 kid = usr::sys0(usr::Nr_clone);
    if (kid == 0) {
        close_fd(fds[0]); close_fd(ack[1]);
        const i64 slept = sleep_ns(50'000'000);
        const bool wrote = !send_data || write_byte(fds[1], 'K') == 1;
        if (!send_data) { close_fd(fds[1]); }
        if (use_poll) { (void)read_byte(ack[0]); } // 保持进程活着，分别检验写入/关闭通知。
        close_fd(fds[1]); close_fd(ack[0]);
        exit_process(slept == 0 && wrote ? 0 : 1);
    }
    close_fd(fds[1]); close_fd(ack[0]);
    if (kid < 0) { close_fd(fds[0]); check("slow fork", false, kid); return; }
    if (use_poll) {
        Poll p{fds[0], 1, 0};
        u64 timeout[2]{2, 0};
        const auto start = now();
        const i64 r = poll_one(p, timeout);
        check("notification before deadline", now() - start < 1'000'000'000ull, r);
        check(send_data ? "slow poll data" : "close wakes poll", r == 1 && (p.revents & 1) != 0, r);
    }
    const i64 r = read_byte(fds[0]);
    check(send_data ? "slow read data" : "close wakes EOF", r == (send_data ? 'K' : 256), r);
    close_fd(fds[0]);
    if (use_poll) { (void)write_byte(ack[1], 'A'); }
    close_fd(ack[1]);
    const i64 status = wait_child(kid);
    check("slow child exit", status == 0, status);
}

volatile u64 g_seen = ~0ull;
void signal_handler(int sig) noexcept { g_seen = static_cast<u64>(sig); }

i64 signal_wait(unsigned mode, int fd) noexcept
{
    if (mode == 0) { return read_byte(fd); }
    if (mode == 1) {
        u64 rem[2]{};
        const i64 r = sleep_ns(5'000'000'000ull, rem);
        return r == -4 && rem[0] <= 5 && rem[0] * 1'000'000'000ull + rem[1] > 1'000'000'000ull
               ? -4 : 999;
    }
    if (mode == 2) {
        Poll p{fd, 1, 0};
        return poll_one(p, nullptr);
    }
    const i64 kid = usr::sys0(usr::Nr_clone);
    if (kid == 0) { (void)sleep_ns(200'000'000); exit_process(0); }
    if (kid < 0) { return 999; }
    unsigned status = 0;
    const i64 r = usr::sys4(usr::Nr_wait4, static_cast<u64>(kid), reinterpret_cast<u64>(&status), 0, 0);
    if (r == -4) { (void)wait_child(kid); }
    return r;
}

void check_signal(unsigned mode, unsigned disposition) noexcept
{
    int data[2]{}, ack[2]{};
    const bool made = usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(data), 0) == 0
                      && usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(ack), 0) == 0;
    check("signal fixture", made, made);
    if (!made) { return; }
    const i64 kid = usr::sys0(usr::Nr_clone);
    if (kid == 0) {
        close_fd(ack[0]);
        g_seen = 0;
        usr::Ksigaction action{disposition == 1 ? 1 : reinterpret_cast<u64>(&signal_handler), 0, 0};
        (void)usr::sys4(usr::Nr_rt_sigaction, 10, reinterpret_cast<u64>(&action), 0, 8);
        u64 mask = 1ull << 10;
        if (disposition == 2) {
            (void)usr::sys4(usr::Nr_rt_sigprocmask, 0, reinterpret_cast<u64>(&mask), 0, 8);
        }
        (void)write_byte(ack[1], 'R'); close_fd(ack[1]);
        if (disposition == 0) { exit_process(signal_wait(mode, data[0]) == -4 && g_seen == 10 ? 0 : 1); }
        const i64 slept = sleep_ns(100'000'000);
        exit_process(slept == 0 && g_seen == 0 ? 0 : 1);
    }
    close_fd(ack[1]);
    if (kid > 0) {
        check("signal child ready", read_byte(ack[0]) == 'R', kid);
        (void)sleep_ns(20'000'000);
        const i64 sent = usr::sys2(usr::Nr_kill, static_cast<u64>(kid), 10);
        check("signal authorized", sent == 0, sent);
        const i64 status = wait_child(kid);
        check(disposition == 0 ? "signal interrupts wait" : "ignored or masked does not interrupt",
              status == 0, status);
    } else { check("signal fork", false, kid); }
    close_fd(ack[0]); close_fd(data[0]); close_fd(data[1]);
}

void check_poll_details() noexcept
{
    Poll invalid{999, 0, 0};
    u64 zero[2]{};
    const i64 r = poll_one(invalid, zero);
    check("poll invalid descriptor", r == 1 && invalid.revents == 0x20, r);
    Poll ignored{-1, 1, 9};
    const i64 neg = poll_one(ignored, zero);
    check("poll negative ignored", neg == 0 && ignored.revents == 0, neg);
    u64 bad[2]{0, 1'000'000'000};
    const i64 e = usr::sys6(usr::Nr_ppoll, 0, 0, reinterpret_cast<u64>(bad), 0, 0, 0);
    check("poll invalid timeout", e == -22, e);
    u64 mask = 0;
    const i64 unsupported = usr::sys6(usr::Nr_ppoll, 0, 0, reinterpret_cast<u64>(zero),
                                      reinterpret_cast<u64>(&mask), 8, 0);
    check("poll mask explicit unsupported", unsupported == -95, unsupported);
    const i64 fault = usr::sys6(usr::Nr_ppoll, 0, 0, 1, 0, 0, 0);
    check("poll timeout pointer", fault == -14, fault);
}

void check_pipe_events() noexcept
{
    int fds[2]{};
    const auto made = usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(fds), 0);
    check("events fixture", made == 0, made);
    if (made != 0) { return; }
    u64 zero[2]{};
    Poll r{fds[0], 5, 0}, w{fds[1], 5, 0};
    check("recv end cannot poll write", poll_one(r, zero) == 0 && r.revents == 0, r.revents);
    const i64 ready = poll_one(w, zero);
    check("send end cannot poll read", ready == 1 && w.revents == 4, w.revents);
    char bytes[4096]{};
    const i64 wrote = usr::sys3(usr::Nr_write, fds[1], reinterpret_cast<u64>(bytes), sizeof(bytes));
    check("fill pipe", wrote == 4096, wrote);
    const i64 full = poll_one(w, zero);
    check("full pipe not writable", full == 0 && w.revents == 0, full);
    (void)read_byte(fds[0]);
    const i64 space = poll_one(w, zero);
    check("read restores writable", space == 1 && w.revents == 4, space);
    close_fd(fds[1]);
    r.events = 0;
    const i64 hup = poll_one(r, zero);
    check("HUP independent of events", hup == 1 && r.revents == 16, r.revents);
    close_fd(fds[0]);
}

bool kill_round() noexcept
{
    int data[2]{}, ack[2]{};
    if (usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(data), 0) != 0
        || usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(ack), 0) != 0) { return false; }
    const i64 kid = usr::sys0(usr::Nr_clone);
    if (kid == 0) {
        close_fd(ack[0]);
        (void)write_byte(ack[1], 'R'); close_fd(ack[1]);
        (void)read_byte(data[0]);
        exit_process(99);
    }
    close_fd(ack[1]);
    if (kid <= 0) { return false; }
    const bool ready = read_byte(ack[0]) == 'R';
    (void)sleep_ns(1'000'000);
    const i64 sent = usr::sys2(usr::Nr_kill, static_cast<u64>(kid), 9);
    close_fd(data[1]);
    const i64 eof = read_byte(data[0]);
    const i64 status = wait_child(kid);
    close_fd(data[0]); close_fd(ack[0]);
    return ready && sent == 0 && eof == 256 && status == 9;
}

void check_exit_reuse() noexcept
{
    unsigned completed = 0;
    while (completed < 32 && kill_round()) { ++completed; }
    check("kill blocked / EOF / reuse 32 rounds", completed == 32, completed);
}

void check_two_readers() noexcept
{
    int data[2]{}, ack[2]{};
    const bool made = usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(data), 0) == 0
                      && usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(ack), 0) == 0;
    check("two readers fixture", made, made);
    if (!made) { return; }
    i64 kids[2]{};
    for (unsigned i = 0; i < 2; ++i) {
        kids[i] = usr::sys0(usr::Nr_clone);
        if (kids[i] == 0) {
            close_fd(data[1]); close_fd(ack[0]);
            (void)write_byte(ack[1], 'R'); close_fd(ack[1]);
            const i64 byte = read_byte(data[0]);
            exit_process(byte == 'M' ? 0 : (byte == 256 ? 1 : 99));
        }
    }
    close_fd(ack[1]); close_fd(data[0]);
    const bool ready = kids[0] > 0 && kids[1] > 0 && read_byte(ack[0]) == 'R' && read_byte(ack[0]) == 'R';
    check("two readers ready", ready, ready);
    const i64 wrote = write_byte(data[1], 'M');
    close_fd(data[1]); close_fd(ack[0]);
    const i64 a = wait_child(kids[0]), b = wait_child(kids[1]);
    check("two readers data then EOF", wrote == 1 && ((a == 0 && b == 256) || (a == 256 && b == 0)), a + b);
}

} // namespace

extern "C" void _start(long argc, char** argv) noexcept
{
    (void)argc; (void)argv;
    g_checks = 0; g_fails = 0;
    check_empty_poll();
    check_timeout();
    check_slow_pipe(false, true);
    check_slow_pipe(false, false);
    check_slow_pipe(true, true);
    check_slow_pipe(true, false);
    check_signal(0, 0);
    check_signal(1, 0);
    check_signal(2, 0);
    check_signal(3, 0);
    check_signal(1, 1);
    check_signal(1, 2);
    check_poll_details();
    check_pipe_events();
    check_exit_reuse();
    check_two_readers();
    text("n2: DONE checks="); number(g_checks); text(" fails="); number(g_fails); text("\n");
    exit_process(g_fails == 0 ? 0 : 1);
}
