/* L1（hosted）`auxv` 表的测试 —— P0-2 的**独立于"代码里写了"的证据**。
 *
 * 被测的是纯核心 `vm::build_auxv`：它在**宿主**上就能跑，不需要 QEMU。
 * 判据（缺一条就失败）：
 *   · 表以 `AT_NULL` 结束，且 `AT_NULL` **之前**没有空洞（count 与实际项数一致）；
 *   · 两个 libc 起动**必读**的键都在：musl 的 `AT_PAGESZ`/`AT_RANDOM`，
 *     glibc 静态的 `AT_PHDR`/`AT_PHNUM`/`AT_PHENT`；
 *   · 传入的值**原样**出现在表里（不是被写死的常量）；
 *   · 表不会溢出 `Max_auxv`。 */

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
    /* 这些数字不是随便取的：= t2 交付的那份静态 busybox 的实测 ELF 头
     *   （e_phoff=64、基址 0x1'0000 ⇒ AT_PHDR=0x1'0040、e_phnum=6、e_phentsize=56、e_entry=0x1'01d4）。*/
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
    expect(has(t, kernel::vm::AT_PAGESZ, 4096), "AT_PAGESZ = 4096（musl 的 page_size）");
    expect(has(t, kernel::vm::AT_CLKTCK, 100), "AT_CLKTCK = 100");
    expect(has(t, kernel::vm::AT_RANDOM, 0x23f'ff0), "AT_RANDOM 指向栈上那 16 字节");
    expect(has(t, kernel::vm::AT_EXECFN, 0x23f'f80), "AT_EXECFN 指向 argv[0]");
    expect(has(t, kernel::vm::AT_SECURE, 0), "AT_SECURE = 0");
    expect(has_key(t, kernel::vm::AT_UID) && has_key(t, kernel::vm::AT_EUID) &&
           has_key(t, kernel::vm::AT_GID) && has_key(t, kernel::vm::AT_EGID),
           "uid/gid 系的四项都在");
    expect(has(t, kernel::vm::AT_BASE, 0), "AT_BASE = 0（静态链接，无解释器）");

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
    /* 同一输入两次调用必须完全一致（纯函数 ⇒ 无隐藏状态）。 */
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
