#include "boot_internal.hpp"
#include <kernel/arch/timer.hpp>
#include <kernel/lib/console.hpp>
#include <kernel/sched/sched.hpp>

/**
 * @brief 等待协议的真实执行体自检，通过 sched/tcb Interface 观察状态。
 * @resp 区分 Blocked 与 yield 轮询，覆盖检查/登记窗口、超时、定向取消和复用。
 * @nonresp 不读私有等待表，不伪造中断或时钟。
 * @onfail 任一状态、唤醒原因或水位不符合协议则使启动自检失败。
 */
namespace kernel::syscall {
namespace {
struct Wait_probe {
    tcb::Id reader = tcb::No_id;
    bool blocked = false, selective = false, event = false, window = false;
    bool timed = false, interrupted = false;
    lib::u64 switches = 0;
};
Wait_probe& probe() noexcept { static Wait_probe state{}; return state; }

void event_reader() noexcept
{
    probe().reader = tcb::current();
    const auto epoch = sched::event_epoch();
    probe().event = sched::wait({sched::Wait_kind::Channel, 7}, epoch, sched::No_deadline)
                   == sched::Wait_result::Event;
    const auto before = sched::wait_stats().parks;
    const auto observed = sched::event_epoch();
    sched::notify({sched::Wait_kind::Channel, 7});
    probe().window = sched::wait({sched::Wait_kind::Channel, 7}, observed, sched::No_deadline)
                    == sched::Wait_result::Event && sched::wait_stats().parks == before;
}
void event_writer() noexcept
{
    probe().blocked = tcb::state_of(probe().reader) == tcb::State::Blocked;
    sched::notify({sched::Wait_kind::Channel, 8});
    probe().selective = tcb::state_of(probe().reader) == tcb::State::Blocked;
    sched::notify({sched::Wait_kind::Channel, 7});
}
void timer_reader() noexcept
{
    const auto start = arch::read_time();
    const auto switches = sched::switches();
    const auto result = sched::wait({sched::Wait_kind::Timer, 0}, sched::event_epoch(),
                                    start + 500'000); // 50 ms
    probe().switches = sched::switches() - switches;
    probe().timed = result == sched::Wait_result::Timeout && arch::read_time() >= start + 500'000;
}
void cancel_reader() noexcept
{
    probe().reader = tcb::current();
    probe().interrupted = sched::wait({sched::Wait_kind::Timer, 0}, sched::event_epoch(),
                                      sched::No_deadline) == sched::Wait_result::Interrupted;
}
void cancel_writer() noexcept { sched::interrupt(probe().reader); }

bool run_pair(tcb::Entry reader, tcb::Entry writer) noexcept
{
    const auto a = sched::spawn(writer, "N2 writer");
    const auto b = sched::spawn(reader, "N2 reader");
    return a.has_value() && b.has_value() && sched::run_all();
}
} // namespace

bool verify_waits() noexcept
{
    if (sched::register_wait_hooks(&arch::read_time, &arch::wait_with_interrupts)) { return false; }
    if (sched::wait({}, sched::event_epoch(), sched::No_deadline) != sched::Wait_result::Unavailable) {
        return false; // idle 不能等待对象
    }
    if (!run_pair(&event_reader, &event_writer)) { return false; }
    if (!probe().blocked || !probe().selective || !probe().event || !probe().window) { return false; }
    const auto timer = sched::spawn(&timer_reader, "N2 timer");
    if (!timer.has_value()) { return false; }
    arch::arm_timer_interrupt(100'000);
    const bool ran = sched::run_all();
    arch::disable_timer_interrupt();
    if (!ran || !probe().timed || probe().switches > 4) { return false; }
    for (unsigned i = 0; i < 64; ++i) {
        probe().interrupted = false;
        if (!run_pair(&cancel_reader, &cancel_writer) || !probe().interrupted) { return false; }
        sched::interrupt(probe().reader);
        if (tcb::state_of(probe().reader) != tcb::State::Unused || sched::wait_stats().active != 0) {
            return false;
        }
    }
    const auto stats = sched::wait_stats();
    lib::kprintf("[m0] N2 waits: parks=%u events=%u timeouts=%u interrupts=%u active=%u timer-switches=%u\n",
                 stats.parks, stats.events, stats.timeouts, stats.interrupts,
                 static_cast<lib::u64>(stats.active), probe().switches);
    return stats.active == 0;
}
} // namespace kernel::syscall
