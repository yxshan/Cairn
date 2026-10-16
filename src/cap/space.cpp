#include <kernel/cap/space.hpp>

/* cap 的副作用外壳：能力表的**单一命名的所有者**（F1 / F4）。
 * 槽位数组放在命名空间作用域而不是栈上：256 × 24 B ≈ 6 KiB，
 * 远超 S4.1 的 `-Wframe-larger-than=4096`。*/

namespace kernel::cap {

namespace {

/* F4 的"单一命名的所有者"：内部链接 + `constinit`，只能经 `boot_space()` 取用。 */
constinit Space g_boot_space{};

} // namespace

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

lib::Optional<lib::Slot_id> Space::install_from(Slot s, lib::Slot_id src) noexcept
{
    for (lib::usize i = 0; i < Slot_count; ++i) {
        if (slots_[i].live) { continue; }

        /* **保留原来的代数**：释放时它已递增，重用时必须沿用，
         * 否则旧的 `Slot_id` 会重新变得有效（重放）。 */
        const lib::u16 gen = slots_[i].gen;

        const bool is_derived = (src.index != 0) || (src.gen != 0);
        slots_[i]        = s;
        slots_[i].gen    = gen;
        slots_[i].live   = true;
        slots_[i].src_index = is_derived ? static_cast<lib::u16>(src.index) : 0;
        slots_[i].src_gen   = is_derived ? src.gen : 0;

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

bool Space::usable_raw(lib::Slot_id id, Kind k, lib::u16 rights, lib::u8 generic) const noexcept
{
    return usable(id, k, rights, generic);
}

lib::Optional<lib::Slot_id> Space::duplicate_slot(lib::Slot_id src) noexcept
{
    if (src.index >= Slot_count) { return lib::Optional<lib::Slot_id>{}; }
    const auto& s = slots_[src.index];
    if (!s.live || s.gen != src.gen) { return lib::Optional<lib::Slot_id>{}; }
    return install_from(s, src);
}

lib::Optional<lib::Slot_id>
Space::install_contents(Kind k, lib::u64 object, lib::u16 rights, lib::u8 generic) noexcept
{
    Slot s{};
    s.kind = k;
    s.object = object;
    s.rights = rights;
    s.generic = static_cast<lib::u8>(generic & lib::GAll.mask);
    return install(s);
}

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
    if (t2.live) { return false; }                // 不覆盖活着的槽位
    const auto gen = t2.gen;                      // **保留目标槽位的代数**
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
    for (usize i = 0; i < Slot_count; ++i) {
        const auto& s = slots_[i];
        if (!s.live) { continue; }

        if (dst.slot_gen(i) != 0 && dst.is_live(i)) { ++st.blocked; continue; }

        Slot copy = s;
        /* 只衰减不提升：掩码原样搬 */
        copy.generic = static_cast<lib::u8>(s.generic & lib::GAll.mask);
        /* 代数是 Slot_id 的一半，必须连它一起搬：子进程的 fd 表里存的是父进程
         * 的槽位号，代数不同就等于号作废（dup/dup3 一律 EMFILE）。 */
        dst.put_at(i, copy);
        ++st.copied;
    }
    return st;
}

bool Space::has_generic(lib::Slot_id id, lib::Generic g) const noexcept
{
    if (id.index >= Slot_count) { return false; }
    const auto& s = slots_[id.index];
    if (!s.live || s.gen != id.gen) { return false; }
    return lib::permits(lib::GenericSet{ s.generic }, g);
}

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

    s.live = false;
    /* 代数递增：旧的 `Slot_id` 立即失效（`gen_matches` 会拒绝它）。 */
    s.gen = static_cast<lib::u16>(s.gen + 1);
    return true;
}

bool Space::usable(lib::Slot_id id, Kind k, lib::u16 rights, lib::u8 generic) const noexcept
{
    if (id.index >= Slot_count) { return false; }
    const auto& s = slots_[id.index];
    return gen_matches(s, id.gen) && slot_grants(s, k, rights, generic);
}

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
