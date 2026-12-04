/**
 * @brief L1 共享打开描述测试：引用生命周期、偏移、陈旧 ID 与容量边界。
 * @resp 通过真实 proc 公开接口验证分配、共享写回、最后引用回收及耗尽后的复用。
 * @nonresp 不读取私有槽位或引用计数，不测试 syscall 授权和跨进程调度。
 * @onfail 任一断言失败则打印对应名称，并以非零退出码报告。
 */
#include <kernel/proc/proc.hpp>

#include <cstdio>

namespace {

using kernel::lib::u64;
using kernel::lib::usize;
using namespace kernel::proc;

int g_failures = 0;
int g_checks = 0;

void check(bool ok, const char* name) noexcept
{
    ++g_checks;
    if (!ok) { ++g_failures; }
    std::printf("  %s %s\n", ok ? "✓" : "✗", name);
}

bool has_offset(u64 id, u64 expected) noexcept
{
    const auto value = ofd_get(id);
    return value.has_value() && value.value().offset == expected;
}

void release_if_live(u64 id) noexcept
{
    if (ofd_get(id).has_value()) { ofd_release(id); }
}

void check_allocation() noexcept
{
    const usize before = ofds_in_use();
    check(!ofd_get(0).has_value(), "零 ID 无效");
    check(!ofd_get(~u64{0}).has_value(), "未分配 ID 无效");
    const u64 first = ofd_alloc();
    const u64 second = ofd_alloc();
    check(first != 0 && second != 0 && first != second, "独立分配得到两个不同有效 ID");
    if (first == 0 || second == 0) {
        release_if_live(first); release_if_live(second);
        return;
    }
    check(has_offset(first, 0) && has_offset(second, 0), "新描述偏移从零开始");
    check(ofds_in_use() == before + 2, "两个独立描述占用两个槽位");
    ofd_set(first, Ofd{true, 37});
    check(has_offset(first, 37), "通过 set 写回公开共享状态");
    check(has_offset(second, 0), "独立分配的描述不共享偏移");
    release_if_live(first); release_if_live(second);
    check(ofds_in_use() == before, "释放独立描述后回到资源基线");
}

void check_references() noexcept
{
    const usize before = ofds_in_use();
    const u64 original = ofd_alloc();
    check(original != 0, "引用测试可分配描述");
    if (original == 0) { return; }
    const u64 retained = original;
    ofd_retain(retained);
    ofd_retain(retained);
    check(ofds_in_use() == before + 1, "保留额外引用不分配额外描述");
    ofd_set(retained, Ofd{true, 123});
    check(has_offset(original, 123), "经保留引用写回的状态由原引用读到");
    ofd_release(original);
    check(has_offset(retained, 123), "释放第一份引用后描述仍有效");
    check(ofds_in_use() == before + 1, "尚有引用时槽位不回收");
    release_if_live(retained);
    check(has_offset(retained, 123), "释放第二份引用后最后引用仍有效");
    release_if_live(retained);
    check(!ofd_get(original).has_value(), "最后引用释放后旧 ID 无效");
    check(ofds_in_use() == before, "最后引用释放后描述数回到基线");
    const u64 replacement = ofd_alloc();
    check(replacement != 0 && replacement != original, "重新分配的 ID 不与旧代数相同");
    check(has_offset(replacement, 0), "重新分配不保留旧偏移");
    check(!ofd_get(original).has_value(), "新分配不会复活旧 ID");
    release_if_live(replacement);
    check(ofds_in_use() == before, "代数测试完成后资源回到基线");
}

usize fill_pool(u64* ids) noexcept
{
    usize count = 0;
    while (count < Ofd_capacity) {
        const u64 id = ofd_alloc();
        if (id == 0) { break; }
        ids[count++] = id;
    }
    return count;
}

void check_capacity() noexcept
{
    const usize before = ofds_in_use();
    u64 ids[Ofd_capacity]{};
    const usize count = fill_pool(ids);
    check(count == Ofd_capacity - before, "恰好分配完公开声明的剩余容量");
    check(ofds_in_use() == Ofd_capacity, "耗尽时在用描述数等于容量");
    const u64 exhausted = ofd_alloc();
    check(exhausted == 0, "容量耗尽明确返回零，不产生降级描述");
    release_if_live(exhausted);
    if (count == 0) { return; }
    const usize hole = count / 2;
    const u64 stale = ids[hole];
    release_if_live(stale);
    ids[hole] = 0;
    check(!ofd_get(stale).has_value(), "释放满池中的一个描述后其旧 ID 无效");
    check(ofds_in_use() == Ofd_capacity - 1, "归还一个槽位后在用数减一");
    const u64 again = ofd_alloc();
    check(again != 0 && again != stale, "归还后可再次分配且代数不复用");
    check(has_offset(again, 0), "满池复用后的描述偏移从零开始");
    check(!ofd_get(stale).has_value(), "满池复用后旧 ID 仍然无效");
    check(ofds_in_use() == Ofd_capacity, "重新分配恢复满池状态");
    const u64 full_again = ofd_alloc();
    check(full_again == 0, "重新耗尽仍明确返回零");
    release_if_live(full_again);
    release_if_live(again);
    for (usize i = 0; i < count; ++i) { release_if_live(ids[i]); }
    check(ofds_in_use() == before, "容量测试释放全部拥有引用后回到基线");
}

} // namespace

int main()
{
    std::printf("L1 共享打开描述测试\n");
    check(ofds_in_use() == 0, "独立测试进程的描述池初始为空");
    check_allocation();
    check_references();
    check_capacity();
    check(ofds_in_use() == 0, "全部测试完成后没有存活描述");
    std::printf("OFD L1 DONE checks=%d fails=%d\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
