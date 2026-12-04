#include <kernel/sched/sched.hpp>

/**
 * @brief 单 hart、关中断的等待登记；记录由 sched 独占，回调来自组合根。
 * @resp 事件窗口复查、Blocked/Ready 转移、超时和取消、记录回收及统计。
 * @nonresp 不判断 fd、信号权限或对象条件；不直接访问时钟硬件。
 * @onfail 无可用记录或运行上下文不合适返回 Unavailable；从不保留失败登记。
 */
namespace kernel::sched {
namespace {
struct Waiter {
    tcb::Id id = tcb::No_id;
    Wait_key key{};
    lib::u64 deadline = No_deadline;
    Wait_result result = Wait_result::Unavailable;
};
struct Waits {
    Waiter slots[Max_entities]{};
    Clock_hook clock = nullptr;
    Idle_hook idle = nullptr;
    lib::u64 epoch = 0;
    Wait_stats stats{};
};
Waits& waits() noexcept { static Waits state{}; return state; }

void finish(Waiter& w, Wait_result reason) noexcept
{
    if (w.id == tcb::No_id || tcb::state_of(w.id) != tcb::State::Blocked) { return; }
    w.result = reason;
    tcb::make_ready(w.id);
    if (reason == Wait_result::Event) { ++waits().stats.events; }
    if (reason == Wait_result::Timeout) { ++waits().stats.timeouts; }
    if (reason == Wait_result::Interrupted) { ++waits().stats.interrupts; }
}

bool matches(Wait_key subscription, Wait_key event) noexcept
{
    if (subscription.kind == Wait_kind::Timer) { return false; }
    if (subscription.kind == Wait_kind::Io) { return event.kind != Wait_kind::Timer; }
    if (subscription.kind == Wait_kind::Channel && event.kind == Wait_kind::Io) { return true; }
    if (subscription.kind == Wait_kind::Process && subscription.object == 0) {
        return event.kind == Wait_kind::Process;
    }
    return subscription.kind == event.kind && subscription.object == event.object;
}
} // namespace

bool register_wait_hooks(Clock_hook clock, Idle_hook idle) noexcept
{
    auto& s = waits();
    if (clock == nullptr || idle == nullptr || s.clock != nullptr) { return false; }
    s.clock = clock;
    s.idle = idle;
    return true;
}
lib::u64 event_epoch() noexcept { return waits().epoch; }

Wait_result wait(Wait_key key, lib::u64 observed, lib::u64 deadline) noexcept
{
    auto& s = waits();
    if (s.clock == nullptr || tcb::current() == idle_id()) {
        return Wait_result::Unavailable;
    }
    if (observed != s.epoch) { return Wait_result::Event; }
    if (deadline != No_deadline && s.clock() >= deadline) { return Wait_result::Timeout; }
    for (auto& w : s.slots) {
        if (w.id != tcb::No_id) { continue; }
        if (!tcb::block_current()) { return Wait_result::Unavailable; }
        w = Waiter{tcb::current(), key, deadline, Wait_result::Unavailable};
        ++s.stats.parks;
        ++s.stats.active;
        yield();
        const auto result = w.result;
        w = Waiter{};
        --s.stats.active;
        return result;
    }
    return Wait_result::Unavailable;
}

void notify(Wait_key key) noexcept
{
    ++waits().epoch;
    for (auto& w : waits().slots) {
        if (matches(w.key, key)) { finish(w, Wait_result::Event); }
    }
}
void interrupt(tcb::Id id) noexcept
{
    for (auto& w : waits().slots) {
        if (w.id == id) { finish(w, Wait_result::Interrupted); }
    }
}
void forget_wait(tcb::Id id) noexcept
{
    for (auto& w : waits().slots) {
        if (w.id != tcb::No_id && w.id == id) {
            w = Waiter{};
            --waits().stats.active;
        }
    }
}
void expire_waits() noexcept
{
    if (waits().clock == nullptr) { return; }
    const auto now = waits().clock();
    for (auto& w : waits().slots) {
        if (w.deadline != No_deadline && now >= w.deadline) { finish(w, Wait_result::Timeout); }
    }
}
void idle_wait() noexcept
{
    // 就绪者可运行时绝不睡 idle；只在整批都阻塞时等时钟/设备事件。
    if (waits().stats.active == 0 || waits().idle == nullptr) { return; }
    waits().idle();
}
Wait_stats wait_stats() noexcept { return waits().stats; }
} // namespace kernel::sched
