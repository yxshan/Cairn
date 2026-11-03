#include <kernel/cap/space.hpp>

/**
 * @brief 能力表的副作用外壳：槽位数组的唯一所有者与全部簿记操作。
 *
 * @resp    持有引导期能力空间的那一份槽位数组（单一命名的所有者），
 *          并提供装填、派生、移动、释放、继承、诊断这些会改状态的入口。
 * @nonresp 不判断「该不该授权」—— 授权策略由调用方（系统调用层）按策略决定；
 *          派生不能放大的编译期部分在 lib 的 Cap 类型里，本文件只管运行期那一层。
 * @onfail  槽位无效、代数不符、表满时返回空 Optional 或 false，不 panic；
 *          调用方必须处理失败（例如把它翻译成 -EBADF / -EMFILE）。
 *
 * @invariant 槽位代数只增不减：释放时递增，复用时沿用该下标此前的代数。
 *            因此一个已释放的 Slot_id 永远不会重新生效（防重放）。
 * @invariant 槽位数组必须活在命名空间作用域而不是栈上：256 个槽位 × 24 B ≈ 6 KiB，
 *            远超编译旗标 `-Wframe-larger-than=4096` 允许的单帧上限 4096 B。
 * @see ADR-0010
 * @see ADR-0019
 */

namespace kernel::cap {

namespace {

//  唯一命名的所有者：内部链接 + constinit，只能经 boot_space() 取用。
// 为什么要 constinit 而不是运行期初始化：引导期就会往这里铸造初始能力，
// 任何「先构造再使用」的顺序假设都会在引导路径上出问题。
constinit Space g_boot_space{};

} // namespace

/**
 * @brief 取引导期能力空间。
 *
 * @return 那份唯一的全局能力空间的引用。
 *
 * @post  返回的引用在整个内核生命周期内有效且同一。
 * @note  之所以不直接暴露全局对象：单一命名的所有者让「谁在改能力表」可被检索。
 */
Space& boot_space() noexcept { return g_boot_space; }

Slot Space::new_slot(Kind k, lib::u64 object, lib::u16 rights, lib::u8 generic) noexcept
{
    Slot s{};
    s.kind    = k;
    s.object  = object;
    s.rights  = rights;
    s.generic = generic;
    return s;
}

lib::Optional<lib::Slot_id> Space::install(Slot s) noexcept { return install_from(s, lib::Slot_id{}); }

//  装填的实现在这里，派生也走它：空槽位扫描 + 代数沿用。
// 之所以让派生复用同一条路径：派生与装填唯一的差别只是「记录来源」，
// 分成两份实现迟早会让某一份漏掉代数沿用。
lib::Optional<lib::Slot_id> Space::install_from(Slot s, lib::Slot_id src) noexcept
{
    // 从前往后找第一个空槽位：低编号留给引导期铸造的能力，fd 的编号也稳定。
    for (lib::usize i = 0; i < Slot_count; ++i) {
        if (slots_[i].live) { continue; }

        //  保留原来的代数：释放时它已递增，重用时必须沿用，
        // 否则旧的 Slot_id 会重新变得有效（重放）。
        const lib::u16 gen = slots_[i].gen;

        //  「是否有来源」必须同时看下标与代数：铸造时两者都是 0。
        // 只看下标的话，编号为 0 的槽位会被误判成「无来源」。
        const bool is_derived = (src.index != 0) || (src.gen != 0);
        slots_[i]        = s;
        slots_[i].gen    = gen;
        slots_[i].live   = true;
        slots_[i].src_index = is_derived ? static_cast<lib::u16>(src.index) : 0;
        slots_[i].src_gen   = is_derived ? src.gen : 0;

        // 返回「下标 + 本次代数」：调用方拿到的编号在本次释放之前一直有效。
        return lib::Optional<lib::Slot_id>{
            lib::Slot_id{ static_cast<lib::u32>(i), gen }
        };
    }
    return lib::Optional<lib::Slot_id>{};   // 表满
}

void Space::clear() noexcept
{
    for (usize i = 0; i < Slot_count; ++i) { slots_[i] = Slot{}; }
}

//  运行期可用性判定。之所以要在 usable 之外再开一个裸入口：
// fd 是能力的视图，中间隔了一层间接，编译期的检查被擦掉了，
// 那一层必须自己再做一次运行期检查，而它手里只有编号没有 Cap 对象。
bool Space::usable_raw(lib::Slot_id id, Kind k, lib::u16 rights, lib::u8 generic) const noexcept
{
    return usable(id, k, rights, generic);
}

/* 运行期收窄（参见 ADR-0024）：授予只能变小。放大与无效编号都返回 false，且不改状态。 */
bool Space::narrow(lib::Slot_id id, lib::u16 rights_mask, lib::u8 generic_mask) noexcept
{
    if (id.index >= Slot_count) { return false; }
    auto& s = slots_[id.index];
    if (!s.live || s.gen != id.gen) { return false; }

    // 单调性：请求的位必须全是当前已有的位（即只能收窄，不能引入新位）。
    // 两次判定都通过之前不写任何字段 —— 否则会出现"权利收窄了、通用位没动"的半成功。
    if ((rights_mask & static_cast<lib::u16>(~s.rights)) != 0) { return false; }
    if ((generic_mask & static_cast<lib::u8>(~s.generic)) != 0) { return false; }

    s.rights = rights_mask;
    s.generic = generic_mask;
    return true;
}

lib::Optional<lib::u32> Space::mask_of(lib::Slot_id id) const noexcept
{
    if (id.index >= Slot_count) { return lib::Optional<lib::u32>{}; }
    const auto& s = slots_[id.index];
    if (!s.live || s.gen != id.gen) { return lib::Optional<lib::u32>{}; }
    return lib::Optional<lib::u32>{
        static_cast<lib::u32>(s.rights) | (static_cast<lib::u32>(s.generic) << 16)};
}

/* 运行期派生：授予逐位相同，不提升。fd 层只有 Slot_id，用不了模板版的 derive。 */
lib::Optional<lib::Slot_id> Space::duplicate_slot(lib::Slot_id src) noexcept
{
    // 先挡越界与陈旧编号，再取内容：不这么做就等于用旧编号读一个已换主的槽位。
    if (src.index >= Slot_count) { return lib::Optional<lib::Slot_id>{}; }
    const auto& s = slots_[src.index];
    if (!s.live || s.gen != src.gen) { return lib::Optional<lib::Slot_id>{}; }
    // 连来源一起交给 install_from：同一下标被复用后，来源记录仍然指得对。
    return install_from(s, src);
}

//  按内容装填 —— 跨进程传递能力只能走这条路：
// 槽位号只在自己进程的能力空间里有意义，所以消息里带的是内容，不是编号。
lib::Optional<lib::Slot_id>
Space::install_contents(Kind k, lib::u64 object, lib::u16 rights, lib::u8 generic) noexcept
{
    Slot s{};
    s.kind = k;
    s.object = object;
    s.rights = rights;
    //  先与通用层的全集求交再落盘：消息来自别的进程，它可能送一个越界的掩码过来，
    // 直接照抄等于让对端决定我们这边的权利宽度。
    s.generic = static_cast<lib::u8>(generic & lib::GAll.mask);
    return install(s);
}

/* 读内容（发送时用）。与 peek 的区别：这里做代数与存活校验，peek 不校验。 */
lib::Optional<Slot> Space::slot_contents(lib::Slot_id id) const noexcept
{
    if (id.index >= Slot_count) { return lib::Optional<Slot>{}; }
    const auto& s = slots_[id.index];
    if (!s.live || s.gen != id.gen) { return lib::Optional<Slot>{}; }
    return lib::Optional<Slot>{ s };
}

bool Space::has_object(lib::u64 object, Kind kind) const noexcept
{
    for (usize i = 0; i < Slot_count; ++i) {
        const auto& s = slots_[i];
        if (s.live && s.object == object && s.kind == kind) { return true; }
    }
    return false;
}

bool Space::install_at(usize index, Slot s) noexcept
{
    if (index >= Slot_count) { return false; }
    auto& t2 = slots_[index];
    if (t2.live) { return false; }                // 不覆盖活着的槽位：那会静默丢掉一个能力
    const auto gen = t2.gen;                      // 保留目标槽位的代数，理由同 install_from
    t2 = s;
    t2.gen = gen;
    t2.live = true;
    return true;
}

bool Space::is_live(usize index) const noexcept
{
    if (index >= Slot_count) { return false; }
    return slots_[index].live;
}

//  逐字写一个槽位：下标与代数都按参数来（只给继承用，它要的是一个镜像，
// 而不是「新装一个能力」—— 所以这里不做代数递增，也不做空槽位搜索）。
void Space::put_at(usize index, Slot s) noexcept
{
    if (index >= Slot_count) { return; }
    s.live = true;
    slots_[index] = s;                 // 逐字写：下标与代数都按来源
}

lib::u16 Space::slot_gen(usize index) const noexcept
{
    if (index >= Slot_count) { return 0; }
    return slots_[index].gen;
}

Space::Inherit_stat Space::inherit_into(Space& dst) const noexcept
{
    Inherit_stat st{};
    // 逐下标扫自己：下标必须原样保留，否则子进程继承来的 fd 会指向别的东西。
    for (usize i = 0; i < Slot_count; ++i) {
        const auto& s = slots_[i];
        if (!s.live) { continue; }

        // 目标位置已被占用就跳过并计数：宁可少给一个能力，也不能覆盖子进程已有的。
        if (dst.slot_gen(i) != 0 && dst.is_live(i)) { ++st.blocked; continue; }

        Slot copy = s;
        //  只衰减不提升：掩码原样搬，且与通用层全集求交，
        // 保证继承这条路径同样不可能把权利放宽。
        copy.generic = static_cast<lib::u8>(s.generic & lib::GAll.mask);
        //  代数是 Slot_id 的一半，必须连它一起搬：子进程的 fd 表里存的是父进程
        // 的槽位号，代数不同就等于号作废（dup/dup3 一律 EMFILE）。
        dst.put_at(i, copy);
        ++st.copied;
    }
    return st;
}

/* 通用权利查询。这是机制查询，不是授权判定：判不判由调用方按策略决定。 */
bool Space::has_generic(lib::Slot_id id, lib::Generic g) const noexcept
{
    if (id.index >= Slot_count) { return false; }
    const auto& s = slots_[id.index];
    if (!s.live || s.gen != id.gen) { return false; }
    return lib::permits(lib::GenericSet{ s.generic }, g);
}

//  移动语义：新槽位先装好，确认成功之后才作废源槽位 ——
// 反过来写（先释放再装）会在表满时把能力弄丢。
lib::Optional<lib::Slot_id> Space::move_to_new(lib::Slot_id src) noexcept
{
    if (src.index >= Slot_count) { return lib::Optional<lib::Slot_id>{}; }
    const auto& s = slots_[src.index];
    if (!s.live || s.gen != src.gen) { return lib::Optional<lib::Slot_id>{}; }

    const auto fresh = install_from(s, src);      // 新槽位，记录来源
    if (!fresh.has_value()) { return lib::Optional<lib::Slot_id>{}; }

    (void)release(src);                           // 源槽位作废（移动语义，与 seL4 一致）
    return fresh;
}

bool Space::release(lib::Slot_id id) noexcept
{
    if (id.index >= Slot_count) { return false; }
    auto& s = slots_[id.index];
    if (!s.live || s.gen != id.gen) { return false; }

    // 先落 live，再递增代数：中间没有被观察到的窗口，本函数不会被抢占重入。
    s.live = false;
    /* 代数递增：旧的 Slot_id 立即失效（gen_matches 会拒绝它）。 */
    s.gen = static_cast<lib::u16>(s.gen + 1);
    return true;
}

//  两道闸门合起来才是「可用」：代数对（不是重放的编号）且授予覆盖（没有放大）。
// 少任何一道，陈旧编号或越权请求就能穿过去。
bool Space::usable(lib::Slot_id id, Kind k, lib::u16 rights, lib::u8 generic) const noexcept
{
    if (id.index >= Slot_count) { return false; }
    const auto& s = slots_[id.index];
    return gen_matches(s, id.gen) && slot_grants(s, k, rights, generic);
}

//  取对象标识。这里不做代数校验：调用方必须先用 usable 过一遍（见 resolve）。
// 越界返回 0 —— 对象标识 0 由引导期保留，不会被当成合法对象。
lib::u64 Space::object_of(lib::Slot_id id) const noexcept
{
    return id.index < Slot_count ? slots_[id.index].object : 0;
}

lib::usize Space::live_count() const noexcept
{
    lib::usize n = 0;
    for (lib::usize i = 0; i < Slot_count; ++i) {
        if (slots_[i].live) { ++n; }
    }
    return n;
}

lib::Optional<Slot> Space::peek(lib::Slot_id id) const noexcept
{
    if (id.index >= Slot_count) { return lib::Optional<Slot>{}; }
    return lib::Optional<Slot>{ slots_[id.index] };
}

} // namespace kernel::cap
