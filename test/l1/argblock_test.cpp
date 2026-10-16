/**
 * @brief L1（宿主）辅助向量表的测试：内核传给用户程序的起动信息是否完整。
 *
 * @resp    验证辅助向量的四项判据：以终止项收尾且其之前没有空洞、
 *          两个 C 库起动必读的键都在、传入的值原样出现（不是写死的常量）、
 *          以及表不会溢出上限。
 * @nonresp 不验证用户程序真的读到这些值（那是端到端层的事），
 *          不测参数块的拷贝与栈布局。
 * @onfail  任何一条不成立时把失败计数加一并在退出码上体现，由构建脚本判定失败。
 *
 * @note 被测的是纯核心，所以在宿主上就能跑，不需要模拟器。
 *       这给了「内核确实写了这些项」一份独立于「代码里写了」的证据。
 * @see ADR-0021
 */

#include <kernel/vm/core_argblock.hpp>

#include <cstdio>

namespace {

int g_failures = 0;

using kernel::vm::Auxv_inputs;
using kernel::vm::Auxv_table;

void expect(bool cond, const char* what) noexcept
{
    if (cond) {
        std::printf("  ✓ %s\n", what);
    } else {
        std::printf("  ✗ %s\n", what);
        ++g_failures;
    }
}

[[nodiscard]] bool has(Auxv_table const& t, kernel::lib::u64 key, kernel::lib::u64 val) noexcept
{
    for (kernel::lib::usize i = 0; i < t.count; ++i) {
        if (t.item[i].key == key) { return t.item[i].val == val; }
    }
    return false;
}

[[nodiscard]] bool has_key(Auxv_table const& t, kernel::lib::u64 key) noexcept
{
    for (kernel::lib::usize i = 0; i < t.count; ++i) {
        if (t.item[i].key == key) { return true; }
    }
    return false;
}

void test_real_busybox_numbers() noexcept
{
    /* 这些数字不是随便取的：它们来自那份静态 busybox 的实测 ELF 头
     * （程序头偏移 64、基址 0x1'0000，于是 AT_PHDR=0x1'0040、
     *   程序头条数 6、每项 56 字节、入口 0x1'01d4）。
     * 用真实值而不是构造值，才能证明「原样带上」这条判据不是自证。 */
    Auxv_inputs in{};
    in.phdr = 0x1'0040;
    in.phent = 56;
    in.phnum = 6;
    in.entry = 0x1'01d4;
    in.random_va = 0x23f'ff0;
    in.execfn_va = 0x23f'f80;

    const Auxv_table t = kernel::vm::build_auxv(in);

    expect(has(t, kernel::vm::AT_PHDR, 0x1'0040), "AT_PHDR 原样带上（glibc 静态起动必需）");
    expect(has(t, kernel::vm::AT_PHENT, 56), "AT_PHENT = e_phentsize");
    expect(has(t, kernel::vm::AT_PHNUM, 6), "AT_PHNUM = e_phnum");
    expect(has(t, kernel::vm::AT_ENTRY, 0x1'01d4), "AT_ENTRY = e_entry");
    // musl 起动时必读页大小；给错会让它的分配器按错误的粒度切堆。
    expect(has(t, kernel::vm::AT_PAGESZ, 4096), "AT_PAGESZ = 4096（musl 的 page_size）");
    expect(has(t, kernel::vm::AT_CLKTCK, 100), "AT_CLKTCK = 100");
    expect(has(t, kernel::vm::AT_RANDOM, 0x23f'ff0), "AT_RANDOM 指向栈上那 16 字节");
    expect(has(t, kernel::vm::AT_EXECFN, 0x23f'f80), "AT_EXECFN 指向 argv[0]");
    expect(has(t, kernel::vm::AT_SECURE, 0), "AT_SECURE = 0");
    expect(has_key(t, kernel::vm::AT_UID) && has_key(t, kernel::vm::AT_EUID) &&
           has_key(t, kernel::vm::AT_GID) && has_key(t, kernel::vm::AT_EGID),
           "uid/gid 系的四项都在");
    expect(has(t, kernel::vm::AT_BASE, 0), "AT_BASE = 0（静态链接，无解释器）");

    // 终止项必须在最后，且在它之前不能再出现一次 —— 提前出现等于表被截断。
    expect(t.count > 0 && t.item[t.count - 1].key == kernel::vm::AT_NULL,
           "最后一项是 AT_NULL");
    bool no_early_null = true;
    for (kernel::lib::usize i = 0; i + 1 < t.count; ++i) {
        if (t.item[i].key == kernel::vm::AT_NULL) { no_early_null = false; }
    }
    expect(no_early_null, "AT_NULL 之前没有提早结束的空洞");
    expect(t.count <= kernel::vm::Max_auxv, "不溢出 Max_auxv");
}

void test_stability() noexcept
{
    /* 同一输入两次调用必须完全一致：一旦结果依赖隐藏状态，
     * 同一份镜像在不同时刻起动的程序会拿到不同的辅助向量。 */
    Auxv_inputs in{};
    in.phdr = 0x10040; in.phent = 56; in.phnum = 6; in.entry = 0x101d4;
    const Auxv_table a = kernel::vm::build_auxv(in);
    const Auxv_table b = kernel::vm::build_auxv(in);
    bool same = (a.count == b.count);
    for (kernel::lib::usize i = 0; same && i < a.count; ++i) {
        same = (a.item[i].key == b.item[i].key) && (a.item[i].val == b.item[i].val);
    }
    expect(same, "同一输入 → 同一张表（纯函数）");
}

} // namespace

int main() noexcept
{
    std::printf("=== auxv 表（P0-2）===\n");
    test_real_busybox_numbers();
    test_stability();
    if (g_failures != 0) {
        std::printf("  ✗ %d 项失败\n", g_failures);
        return 1;
    }
    std::printf("  ✓ auxv 表全部判据通过\n");
    return 0;
}
