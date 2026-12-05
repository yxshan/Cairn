#include <kernel/arch/mem.hpp>
#include <kernel/dev/console.hpp>
#include <kernel/vm/addr.hpp>

/**
 * @brief QEMU virt 的 NS16550A 接收队列。
 * @resp 有界采样并保存字节，保持设备逻辑与调度分离。
 * @nonresp 不直接通知等待者，不解释字节的终端含义。
 * @onfail 空时返回无数据，队列满时暂停取样。
 */

namespace kernel::dev {
namespace {
constexpr lib::u64 Uart_pa = 0x1000'0000;
constexpr lib::u64 Line_status = 5;
constexpr lib::u8 Data_ready = 1;
constexpr lib::usize Rx_capacity = 256;
constexpr lib::usize Tick_budget = 16;

struct Receiver {
    lib::u8 bytes[Rx_capacity]{};
    lib::usize head = 0;
    lib::usize count = 0;
    bool enabled = false;
};

Receiver& receiver() noexcept
{
    static Receiver state{};
    return state;
}
} // namespace

void console_set_input(bool enabled) noexcept
{
    auto& rx = receiver();
    rx.head = 0;
    rx.count = 0;
    rx.enabled = enabled;
}

bool console_input_enabled() noexcept { return receiver().enabled; }

bool console_sample() noexcept
{
    auto& rx = receiver();
    if (!rx.enabled) { return false; }
    const auto base = vm::mmio_kva(Uart_pa);
    const auto before = rx.count;
    for (lib::usize i = 0; i < Tick_budget && rx.count < Rx_capacity; ++i) {
        if ((arch::mmio_read8(base + Line_status) & Data_ready) == 0) { break; }
        const auto next = (rx.head + rx.count) % Rx_capacity;
        rx.bytes[next] = arch::mmio_read8(base);
        ++rx.count;
    }
    return rx.count != before;
}

bool console_readable() noexcept { return receiver().count != 0; }

lib::Optional<lib::u8> console_take_byte() noexcept
{
    auto& rx = receiver();
    if (!console_readable()) { return {}; }
    const auto byte = rx.bytes[rx.head];
    rx.head = (rx.head + 1) % Rx_capacity;
    --rx.count;
    return {byte};
}
} // namespace kernel::dev
