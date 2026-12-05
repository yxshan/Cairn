#include <kernel/proc/proc.hpp>
#include <kernel/lib/assert.hpp>

/**
 * @brief 普通文件的共享打开描述池，独立于进程能力与 fd 权利。
 * @resp 保存带代数的描述、共享偏移及 fd/消息持有的引用，最后引用释放时回收。
 * @nonresp 不授权文件操作，不解析文件内容，不实现阻塞 I/O 或状态标志。
 * @onfail 分配耗尽返回 0；内部引用协议错误触发断言，不退回私有偏移。
 */
namespace kernel::proc {
namespace {

struct Entry {
    lib::u32 generation = 0;
    lib::u32 refs = 0;
    lib::u64 offset = 0;
    lib::u64 file = 0;
    File_drop drop = nullptr;
};

struct Pool { Entry slots[Ofd_capacity]{}; };

Pool& pool() noexcept
{
    static Pool state{};
    return state;
}

[[nodiscard]] Entry* lookup(lib::u64 id) noexcept
{
    const lib::u64 index = id & 0xFFFF'FFFFull;
    if (index == 0 || index > Ofd_capacity) { return nullptr; }
    auto& slot = pool().slots[index - 1];
    if (slot.refs == 0 || slot.generation != (id >> 32)) { return nullptr; }
    return &slot;
}

} // namespace

lib::u64 ofd_alloc(lib::u64 file, File_drop drop) noexcept
{
    for (lib::u64 i = 0; i < Ofd_capacity; ++i) {
        auto& slot = pool().slots[i];
        if (slot.refs != 0 || slot.generation == 0xFFFF'FFFFu) { continue; }
        ++slot.generation;
        slot.refs = 1;
        slot.offset = 0;
        slot.file = file;
        slot.drop = drop;
        return (static_cast<lib::u64>(slot.generation) << 32) | (i + 1);
    }
    return 0;
}

lib::Optional<Ofd> ofd_get(lib::u64 id) noexcept
{
    const auto* slot = lookup(id);
    if (slot == nullptr) { return lib::Optional<Ofd>{}; }
    return lib::Optional<Ofd>{ Ofd{ true, slot->offset } };
}

void ofd_set(lib::u64 id, Ofd value) noexcept
{
    auto* slot = lookup(id);
    KASSERT(slot != nullptr);
    slot->offset = value.offset;
}

void ofd_retain(lib::u64 id) noexcept
{
    auto* slot = lookup(id);
    KASSERT(slot != nullptr);
    ++slot->refs;
}

void ofd_release(lib::u64 id) noexcept
{
    auto* slot = lookup(id);
    KASSERT(slot != nullptr);
    --slot->refs;
    if (slot->refs == 0 && slot->drop != nullptr) { slot->drop(slot->file); }
}

lib::usize ofds_in_use() noexcept
{
    lib::usize count = 0;
    for (const auto& slot : pool().slots) { if (slot.refs != 0) { ++count; } }
    return count;
}

} // namespace kernel::proc
