#include <kernel/arch/mem.hpp>
#include <kernel/dev/console.hpp>
#include <kernel/vm/addr.hpp>

/**
 * @brief QEMU virt 的 NS16550A 接收队列。
 * @resp 有界采样、终端行输入与回显，保持设备逻辑与调度分离。
 * @nonresp 不直接通知等待者，不决定进程的前台归属。
 * @onfail 空时返回无数据，队列满时暂停取样。
 */

namespace kernel::dev {
namespace {
constexpr lib::u64 Uart_pa = 0x1000'0000;
constexpr lib::u64 Line_status = 5;
constexpr lib::u8 Data_ready = 1;
constexpr lib::u8 Tx_empty = 0x20;
constexpr lib::usize Rx_capacity = 256;
constexpr lib::usize Tick_budget = 16;

enum class Boundary : lib::u8 { None, Line, Eof };
struct Input_cell {
    lib::u8 byte = 0;
    Boundary boundary = Boundary::None;
};

struct Receiver {
    Input_cell cells[Rx_capacity]{};
    lib::usize head = 0;
    lib::usize count = 0;
    lib::usize committed = 0;
    Console_input input = Console_input::Disabled;
    Console_settings settings{};
    bool interrupted = false;
    lib::u8 echo[3]{};
    lib::usize echo_pos = 0;
    lib::usize echo_end = 0;

    [[nodiscard]] bool ready() const noexcept
    {
        return echo_pos == echo_end && committed != 0;
    }

    [[nodiscard]] bool can_sample() const noexcept
    {
        return count < Rx_capacity || settings.signals;
    }

    void push(lib::u8 byte, Boundary boundary = Boundary::None) noexcept
    {
        cells[(head + count) % Rx_capacity] = {byte, boundary};
        ++count;
    }

    void pop() noexcept
    {
        head = (head + 1) % Rx_capacity;
        --count;
        --committed;
    }

    void commit_pending() noexcept
    {
        if (count != committed) { cells[(head + count - 1) % Rx_capacity].boundary = Boundary::Line; }
        committed = count;
    }

    void queue_echo(lib::u8 byte) noexcept
    {
        if (!settings.echo) { return; }
        echo_pos = 0;
        echo_end = 0;
        if (byte == '\n') { echo[echo_end++] = '\r'; }
        echo[echo_end++] = byte;
    }
};

Receiver& receiver() noexcept
{
    static Receiver state{};
    return state;
}

void accept_canonical(Receiver& rx, lib::u8 byte) noexcept
{
    if (rx.settings.eof != 0 && byte == rx.settings.eof) {
        if (rx.count == rx.committed && rx.count < Rx_capacity) { rx.push(0, Boundary::Eof); ++rx.committed; }
        else { rx.commit_pending(); }
        return;
    }
    if (rx.settings.erase != 0 && byte == rx.settings.erase) {
        if (rx.count == rx.committed) { return; }
        --rx.count;
        if (rx.settings.echo && rx.settings.echo_erase) {
            rx.echo[0] = '\b';
            rx.echo[1] = ' ';
            rx.echo[2] = '\b';
            rx.echo_pos = 0;
            rx.echo_end = 3;
        }
        return;
    }
    // 保留一个槽给换行。行满时仍处理擦除和 EOF。
    const auto limit = byte == '\n' ? Rx_capacity : Rx_capacity - 1;
    if (rx.count >= limit) { return; }
    rx.push(byte);
    if (byte == '\n') { rx.commit_pending(); }
    rx.queue_echo(byte);
}

void accept_byte(Receiver& rx, lib::u8 byte) noexcept
{
    if (rx.settings.signals && rx.settings.interrupt != 0 && byte == rx.settings.interrupt) {
        rx.head = 0;
        rx.count = 0;
        rx.committed = 0;
        rx.interrupted = true;
        return;
    }
    if (rx.settings.cr_to_nl && byte == '\r') { byte = '\n'; }
    if (rx.settings.canonical) { accept_canonical(rx, byte); return; }
    if (rx.count == Rx_capacity) { return; }
    rx.push(byte);
    ++rx.committed;
    rx.queue_echo(byte);
}

bool flush_echo(Receiver& rx, lib::u64 base) noexcept
{
    // 中断内只按 UART 就绪位尝试发送。剩余字节留给下一 tick。
    while (rx.echo_pos < rx.echo_end) {
        if ((arch::mmio_read8(base + Line_status) & Tx_empty) == 0) { return false; }
        arch::store_u8(base, rx.echo[rx.echo_pos++]);
    }
    return true;
}
} // namespace

void console_set_input(Console_input input) noexcept
{
    auto& rx = receiver();
    rx.head = 0;
    rx.count = 0;
    rx.committed = 0;
    rx.interrupted = false;
    rx.echo_pos = 0;
    rx.echo_end = 0;
    rx.input = input;
    rx.settings = Console_settings{};
    if (input == Console_input::Raw) {
        rx.settings = Console_settings{.canonical = false, .echo = false,
                                       .echo_erase = false, .cr_to_nl = false};
    }
    if (input == Console_input::Terminal) {
        rx.settings.signals = true;
        rx.settings.interrupt = 3;
    }
}

bool console_input_enabled() noexcept { return receiver().input != Console_input::Disabled; }

Console_settings console_settings() noexcept { return receiver().settings; }

void console_set_settings(Console_settings settings) noexcept
{
    auto& rx = receiver();
    // 模式切换不重新解释已经接收的字节。保留行界和已经排队的 EOF。
    const bool mode_changed = settings.canonical != rx.settings.canonical;
    rx.settings = settings;
    if (!mode_changed) { return; }
    rx.commit_pending();
    if (!settings.canonical || rx.count == 0) { return; }
    auto& last = rx.cells[(rx.head + rx.count - 1) % Rx_capacity].boundary;
    if (last == Boundary::None) { last = Boundary::Line; }
}

bool console_sample() noexcept
{
    auto& rx = receiver();
    if (!console_input_enabled()) { return false; }
    const auto base = vm::mmio_kva(Uart_pa);
    const bool before = rx.ready();
    for (lib::usize i = 0; i < Tick_budget && flush_echo(rx, base) && rx.can_sample(); ++i) {
        if ((arch::mmio_read8(base + Line_status) & Data_ready) == 0) { break; }
        accept_byte(rx, arch::mmio_read8(base));
    }
    (void)flush_echo(rx, base);
    return !before && rx.ready();
}

bool console_readable() noexcept { return receiver().ready(); }

bool console_take_interrupt() noexcept
{
    auto& rx = receiver();
    const bool found = rx.interrupted;
    rx.interrupted = false;
    return found;
}

lib::Optional<lib::usize> console_read(lib::Span<lib::u8> out) noexcept
{
    auto& rx = receiver();
    if (!rx.ready()) { return {}; }
    if (rx.cells[rx.head].boundary == Boundary::Eof) { rx.pop(); return {0}; }
    lib::usize count = 0;
    while (count < out.size() && rx.committed != 0) {
        const auto cell = rx.cells[rx.head];
        if (cell.boundary == Boundary::Eof) { break; }
        out[count++] = cell.byte;
        rx.pop();
        if (rx.settings.canonical && cell.boundary == Boundary::Line) { break; }
    }
    return {count};
}
} // namespace kernel::dev
