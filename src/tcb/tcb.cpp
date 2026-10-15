#include <kernel/arch/mem.hpp>
#include <kernel/lib/core_optional.hpp>
#include <kernel/lib/types.hpp>
#include <kernel/tcb/tcb.hpp>
#include <kernel/vm/addr.hpp>
#include <kernel/vm/phys.hpp>

extern "C" void tcb_switch(kernel::lib::u64* save_sp, void* next);

namespace kernel::tcb {

using lib::usize;   // 表索引与循环计数

namespace {

/* ★★ **执行体槽位数**。V14 实测踩到的坑（必须与 `sched::Max_entities` 一起看）：
 *   这个表是**独立**的上限，而 `sched::spawn` 只查 `Max_entities`。两个上限不一致时，
 *   症状是"前 N 个 fork 都成功、第 N+1 个静默失败"（`clone` 回 `-EAGAIN`）——
 *   busybox 的那次 `clone` 就正好撞在旧值 8 上（idle + init + 5 个子进程 = 7，
 *   再加一个就需要第 9 个槽位）。每槽位只是一页内核栈，32 个 = 128 KiB，便宜。
 *   ⚠️ 槽位要到 `tcb::destroy`（`sched::run_all` 的收尾）才回收，所以**已死的执行体
 *   仍然占着槽位** —— 这就是"跑到中途才失败"的原因。 */
inline constexpr usize Max_tcbs    = 32;
inline constexpr usize Frame_words = 13;   // ra + s0..s11 —— **必须与 switch.S 一致**

struct Tcb_record {
    lib::u64    sp      = 0;               // **首字段**（switch.S 按偏移 0 取）
    Id          id      = No_id;
    State       state   = State::Unused;
    Entry       entry   = nullptr;
    Exit_hook   on_exit = nullptr;
    const char* name    = "";
    lib::u64    stack_pa = 0;              // 0 表示"没有自己的栈"（idle 就是）
    lib::u64    user     = 0;              // 调用方自己解释的一格数据
};

/* F4 的单一命名的所有者 */
constinit Tcb_record g_tcbs[Max_tcbs]{};
constinit Id         g_current  = No_id;
constinit lib::u64   g_switches = 0;

[[nodiscard]] Tcb_record* find(Id id) noexcept
{
    for (usize i = 0; i < Max_tcbs; ++i) {
        if (g_tcbs[i].state != State::Unused && g_tcbs[i].id == id) { return &g_tcbs[i]; }
    }
    return nullptr;
}

/* 蹦床：**第一次切到一个新执行体时 `ret` 会进到这里**。
 * 它跑在该执行体自己的栈上，所以这里的局部变量是它私有的。 */
extern "C" void tcb_trampoline() noexcept;

} // namespace

Id adopt_current(const char* name) noexcept
{
    for (usize i = 0; i < Max_tcbs; ++i) {
        if (g_tcbs[i].state == State::Unused) {
            g_tcbs[i].id    = static_cast<Id>(i + 1);
            g_tcbs[i].state = State::Running;
            g_tcbs[i].name  = name;
            g_current       = g_tcbs[i].id;
            return g_current;
        }
    }
    return No_id;
}

lib::Optional<Id> create(Entry entry, Exit_hook on_exit, const char* name) noexcept
{
    if (entry == nullptr) { return lib::Optional<Id>{}; }

    Id slot_index = Max_tcbs;                       // 哨兵
    for (usize i = 0; i < Max_tcbs; ++i) {
        if (g_tcbs[i].state == State::Unused) { slot_index = i; break; }
    }
    if (slot_index == Max_tcbs) { return lib::Optional<Id>{}; }

    const auto frame = vm::alloc_frame();
    if (!frame.has_value()) { return lib::Optional<Id>{}; }

    auto& t = g_tcbs[slot_index];
    t.id = static_cast<Id>(slot_index + 1);
    t.state = State::Ready;
    t.entry = entry;
    t.on_exit = on_exit;
    t.name = name;
    t.stack_pa = frame.value().raw;

    /* ---- 布置初始栈：**与 switch.S 的恢复顺序逐字段一致** ----
     * switch.S 恢复时依次 `ld ra, 0(sp)` 然后 s0..s11，最后 `addi sp, sp, 104; ret`。
     * 所以这里在 sp+0 放**蹦床的地址**当 ra ⇒ 第一次切到它就"ret 进蹦床"。 */
    const lib::u64 top = vm::direct_kva(t.stack_pa) + vm::PAGE_SIZE;
    const lib::u64 sp  = (top - Frame_words * 8) & ~0xFULL;      // 16 字节对齐
    arch::store_u64(sp, arch::fn_addr(&tcb_trampoline));
    for (usize i = 1; i < Frame_words; ++i) { arch::store_u64(sp + i * 8, 0); }
    t.sp = sp;

    return lib::Optional<Id>{ t.id };
}

void release_stack(Id id) noexcept
{
    auto* t = find(id);
    if (t == nullptr || t->state != State::Dead || t->stack_pa == 0) { return; }
    vm::free_frame(vm::Phys_addr{ t->stack_pa });
    t->stack_pa = 0;
    /* ★ 状态**必须保持 `Dead`**：`sched::all_finished` 靠它判断整批结束；
     *   记录留到 `destroy` 再置 `Unused`（那才是"槽位可以复用"的时刻）。 */
}

void destroy(Id id) noexcept
{
    auto* t = find(id);
    if (t == nullptr || t->state != State::Dead) { return; }
    /* 栈可能已经被 `release_stack` 提前还掉了 —— 那就只剩记录的复位。 */
    if (t->stack_pa != 0) {
        vm::free_frame(vm::Phys_addr{ t->stack_pa });
        t->stack_pa = 0;
    }
    t->entry = nullptr;
    t->on_exit = nullptr;
    /* ★★ **槽位复用时必须清干净**：`user` 那一格是 pid（`proc` 借它存"我是谁"）。
     *   不清的话，新执行体在 `proc::bind` 之前被问到"你是谁"会拿到**上一个进程的 pid**
     *   —— 一旦切换发生在 `sched::spawn` 与 `proc::bind` 之间（抢占打开后就会），
     *   那是一个**身份错乱**的窗口。 */
    t->user = 0;
    t->name = "";
    t->state = State::Unused;
    t->id = No_id;
}

void mark_dead(Id id) noexcept
{
    auto* t = find(id);
    if (t != nullptr) { t->state = State::Dead; }
}

Id current() noexcept { return g_current; }

State state_of(Id id) noexcept
{
    const auto* t = find(id);
    return t != nullptr ? t->state : State::Unused;
}

const char* name_of(Id id) noexcept
{
    const auto* t = find(id);
    return t != nullptr ? t->name : "";
}

lib::u64 stack_switches() noexcept { return g_switches; }

void set_user_data(Id id, lib::u64 v) noexcept
{
    auto* t = find(id);
    if (t != nullptr) { t->user = v; }
}

lib::u64 user_data(Id id) noexcept
{
    const auto* t = find(id);
    return t != nullptr ? t->user : 0;
}

void switch_to(Id next) noexcept
{
    auto* cur = find(g_current);
    auto* nxt = find(next);

    /* 不能切到不存在、已死、或未使用的执行体上 —— 静默返回而不是跑飞 */
    if (nxt == nullptr) { return; }
    if (nxt->state != State::Ready && nxt->state != State::Running) { return; }
    if (nxt == cur) { return; }

    /* ⚠️ **只有正在跑的才降为就绪**。
     * 无条件写 Ready 会让**已死的执行体复活** —— `on_entity_exit` 里
     * "死掉的那个"就是 cur，它会被重新标成 Ready，于是后面又被切回去，
     * 跑进蹦床尾部的兜底循环里挂死。（M0-9 实测踩到：表现为 A2 之后没有任何输出、
     * 也没有 panic —— 只是不动了。） */
    if (cur != nullptr && cur->state == State::Running) { cur->state = State::Ready; }
    nxt->state = State::Running;
    g_current = next;
    ++g_switches;

    tcb_switch(&cur->sp, nxt);
}

/* 定义在命名空间内（好看见上面的表），但用 C 链接名供 switch.S 的初始栈引用。 */
extern "C" void tcb_trampoline() noexcept
{
    const Id me = g_current;
    auto* t = find(me);
    if (t == nullptr) { for (;;) { asm volatile("wfi"); } }

    const Entry fn = t->entry;
    if (fn != nullptr) { fn(); }

    /* 入口返回了：标记已死，然后交给 `sched` 给的出口钩子（它负责切走，不返回） */
    t->state = State::Dead;
    const Exit_hook h = t->on_exit;
    if (h != nullptr) { h(); }

    for (;;) { asm volatile("wfi"); }     // 兜底：出口钩子不该返回
}

} // namespace kernel::tcb
