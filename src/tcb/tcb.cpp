#include <kernel/arch/mem.hpp>
#include <kernel/lib/core_optional.hpp>
#include <kernel/lib/types.hpp>
#include <kernel/tcb/tcb.hpp>
#include <kernel/vm/addr.hpp>
#include <kernel/vm/phys.hpp>

extern "C" void tcb_switch(kernel::lib::u64* save_sp, void* next);

/**
 * @brief 执行体控制块：槽位表、初始内核栈的布置、状态迁移、上下文切换入口。
 *
 * @resp    维护执行体记录表（栈指针、标识、状态、入口、退出钩子、内核栈帧），
 *          在创建时按汇编例程的恢复顺序布置初始栈，并提供切换与状态查询。
 * @nonresp 不认识调度策略（谁该跑由 sched 决定），不认识进程与地址空间；
 *          不做栈的对齐之外的栈增长检查（v1 每执行体一页）。
 * @onfail  创建失败返回空 Optional：入口为空、槽位表满、取不到栈帧；
 *          切换到一个不存在的执行体时静默返回，绝不跑飞。
 *
 * @warning 本文件与 switch.S 之间有两条必须逐字对齐的约定：
 *          记录的首字段必须是栈指针、初始栈里的字序必须与汇编的恢复顺序一致。
 *          任何一边改了另一边不改，症状是切换后的第一次返回跳到错误地址。
 * @invariant 槽位要到 destroy 才回收，因此已死的执行体仍然占着槽位 ——
 *            这是「跑到中途才失败」的根因，两个上限必须一起看。
 * @see ADR-0019
 */

namespace kernel::tcb {

using lib::usize;   // 表索引与循环计数

namespace {

//  执行体槽位数。这里是一个独立的上限，而 `sched::spawn` 只查 `sched::Max_entities`；
// 两个上限不一致时，症状是「前 N 个 fork 都成功、第 N+1 个静默失败」
// （clone 回 -EAGAIN）。实测踩过这个坑：busybox 的那次 clone 正好撞在旧值 8 上
// （idle + init + 5 个子进程 = 7，再来一个就需要第 9 个槽位）。
// 每槽位只是一页内核栈，32 个 = 128 KiB，便宜，所以取宽一点。
// 注意槽位要到 `tcb::destroy`（`sched::run_all` 的收尾）才回收，所以已死的执行体仍然占着槽位 ——
// 这就是「跑到中途才失败」的原因。
inline constexpr usize Max_tcbs    = 32;

/* ra + s0..s11 共 13 个字 —— 必须与 switch.S 的恢复顺序逐字段一致。 */
inline constexpr usize Frame_words = 13;

struct Tcb_record {
    lib::u64    sp      = 0;               // 首字段：switch.S 按偏移 0 取
    Id          id      = No_id;
    State       state   = State::Unused;
    Entry       entry   = nullptr;
    Exit_hook   on_exit = nullptr;
    const char* name    = "";
    lib::u64    stack_pa = 0;              // 0 表示「没有自己的栈」（idle 就是）
    lib::u64    user     = 0;              // 调用方自己解释的一格数据
};

/* 单一命名的所有者：执行体表与当前执行体只能经本文件的接口改动。 */
constinit Tcb_record g_tcbs[Max_tcbs]{};
constinit Id         g_current  = No_id;
constinit lib::u64   g_switches = 0;

//  按标识查记录。必须同时看状态：未使用槽位里的 id 是陈旧值，
// 只比 id 会把一个已回收的槽位认成活的。
[[nodiscard]] Tcb_record* find(Id id) noexcept
{
    for (usize i = 0; i < Max_tcbs; ++i) {
        if (g_tcbs[i].state != State::Unused && g_tcbs[i].id == id) { return &g_tcbs[i]; }
    }
    return nullptr;
}

//  蹦床：第一次切到一个新执行体时，汇编例程的 ret 会进到这里。
// 它跑在该执行体自己的栈上，所以这里的局部变量是它私有的。
extern "C" void tcb_trampoline() noexcept;

} // namespace

//  把「当前已经在跑的上下文」收养成一个执行体（idle 走这条路）。
// 它没有自己的栈，所以 stack_pa 留 0 —— 0 这个哨兵同时也是「不必归还帧」的判据。
Id adopt_current(const char* name) noexcept
{
    for (usize i = 0; i < Max_tcbs; ++i) {
        if (g_tcbs[i].state == State::Unused) {
            // 标识从 1 开始：0（No_id）留给「没有执行体」这个含义。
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
    // 没有入口的执行体一被切到就会空转，所以入口为空是硬错误。
    if (entry == nullptr) { return lib::Optional<Id>{}; }

    Id slot_index = Max_tcbs;                       // 哨兵
    for (usize i = 0; i < Max_tcbs; ++i) {
        if (g_tcbs[i].state == State::Unused) { slot_index = i; break; }
    }
    // 表满：先报失败，不要先取栈帧（否则会漏还一个帧）。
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

    //  ---- 布置初始栈：与 switch.S 的恢复顺序逐字段一致 ----
    // switch.S 恢复时依次 `ld ra, 0(sp)` 然后 s0..s11，最后 `addi sp, sp, 104; ret`。
    // 所以这里在 sp+0 放蹦床的地址当 ra，第一次切到它就「ret 进蹦床」。
    const lib::u64 top = vm::direct_kva(t.stack_pa) + vm::PAGE_SIZE;
    // 16 字节对齐：RISC-V 的 ABI 要求栈指针对齐，且对齐后 sp+0 的取字才不会跨缓存行。
    const lib::u64 sp  = (top - Frame_words * 8) & ~0xFULL;
    arch::store_u64(sp, arch::fn_addr(&tcb_trampoline));
    // 其余 12 个寄存器初值为 0：新执行体不该继承任何上一个执行体的寄存器内容。
    for (usize i = 1; i < Frame_words; ++i) { arch::store_u64(sp + i * 8, 0); }
    t.sp = sp;

    return lib::Optional<Id>{ t.id };
}

void release_stack(Id id) noexcept
{
    auto* t = find(id);
    // 只还「已死且确实有栈」的：活着的执行体还在用它自己的栈。
    if (t == nullptr || t->state != State::Dead || t->stack_pa == 0) { return; }
    vm::free_frame(vm::Phys_addr{ t->stack_pa });
    t->stack_pa = 0;
    //  状态必须保持 Dead：sched::all_finished 靠它判断整批结束；
    // 记录留到 destroy 再置未使用（那才是「槽位可以复用」的时刻）。
    // 提前置未使用会让整批结束的判定永远为假。
}

void destroy(Id id) noexcept
{
    auto* t = find(id);
    // 只有已死的才能销毁：销毁一个还在跑的执行体等于把它的栈从脚下抽走。
    if (t == nullptr || t->state != State::Dead) { return; }
    /* 栈可能已经被 release_stack 提前还掉了 —— 那就只剩记录的复位。 */
    if (t->stack_pa != 0) {
        vm::free_frame(vm::Phys_addr{ t->stack_pa });
        t->stack_pa = 0;
    }
    t->entry = nullptr;
    t->on_exit = nullptr;
    //  槽位复用时必须清干净：user 那一格是 pid（proc 借它存「我是谁」）。
    // 不清的话，新执行体在 proc::bind 之前被问到「你是谁」会拿到上一个进程的 pid
    // —— 一旦切换发生在 sched::spawn 与 proc::bind 之间（抢占打开后就会），
    // 那是一个身份错乱的窗口。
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

bool block_current() noexcept
{
    auto* t = find(g_current);
    if (t == nullptr || t->state != State::Running) { return false; }
    t->state = State::Blocked;
    return true;
}

void make_ready(Id id) noexcept
{
    auto* t = find(id);
    if (t != nullptr && t->state == State::Blocked) { t->state = State::Ready; }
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

    //  只有正在跑的才降为就绪。
    // 无条件写就绪会让已死的执行体复活 —— `on_entity_exit` 里「死掉的那个」就是 cur，
    // 它会被重新标成就绪，于是后面又被切回去，跑进蹦床尾部的兜底循环里挂死。
    // 实测踩到过：表现为某个执行体之后没有任何输出、也没有 panic，只是不动了。
    if (cur != nullptr && cur->state == State::Running) { cur->state = State::Ready; }
    nxt->state = State::Running;
    g_current = next;
    ++g_switches;

    //  先把状态与当前标识都落好，再进汇编例程 ——
    // 汇编例程返回时已经在另一个执行体的上下文里了。
    tcb_switch(&cur->sp, nxt);
}

/* 定义在命名空间内（好看见上面的表），但用 C 链接名供 switch.S 的初始栈引用。 */
extern "C" void tcb_trampoline() noexcept
{
    const Id me = g_current;
    auto* t = find(me);
    // 找不到记录说明表与当前标识不一致；此时只能停住，绝不能返回。
    if (t == nullptr) { for (;;) { asm volatile("wfi"); } }

    // 先把入口取出来再调用：调用之后这个记录可能已经被回收。
    const Entry fn = t->entry;
    if (fn != nullptr) { fn(); }

    //  入口返回了：标记已死，然后交给 sched 给的出口钩子
    // （钩子负责切走，且不返回）。
    t->state = State::Dead;
    const Exit_hook h = t->on_exit;
    if (h != nullptr) { h(); }

    for (;;) { asm volatile("wfi"); }     // 兜底：出口钩子不该返回
}

} // namespace kernel::tcb
