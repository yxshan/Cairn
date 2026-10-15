#include <kernel/vm/core_argblock.hpp>

/* vm 纯核心：`auxv` 表的构造（P0-2）。**没有副作用** —— 不碰内存、不调 `arch::`。 */

namespace kernel::vm {

namespace {

static_assert(sizeof(Auxv_pair) == 16, "auxv 的每一项是两个 u64");
static_assert(Max_auxv >= 20, "表要装得下全部键 + AT_NULL");

void put(Auxv_table& t, lib::u64 key, lib::u64 val) noexcept
{
    if (t.count < Max_auxv) {
        t.item[t.count].key = key;
        t.item[t.count].val = val;
        ++t.count;
    }
}

} // namespace

Auxv_table build_auxv(Auxv_inputs const& in) noexcept
{
    Auxv_table t{};

    /* 顺序不重要（内核与 libc 都是逐项扫描到 AT_NULL），但**固定顺序**让日志/比对可读。 */
    put(t, AT_PAGESZ, in.pagesz);
    put(t, AT_CLKTCK, in.clktck);
    put(t, AT_PHDR,   in.phdr);
    put(t, AT_PHNUM,  in.phnum);
    put(t, AT_PHENT,  in.phent);
    put(t, AT_ENTRY,  in.entry);
    put(t, AT_BASE,   0);                     // 静态链接：无解释器
    put(t, AT_UID,    0);                     // 合成视图（不参与内核判定）
    put(t, AT_EUID,   0);
    put(t, AT_GID,    0);
    put(t, AT_EGID,   0);
    put(t, AT_SECURE, 0);
    put(t, AT_HWCAP,  0);                     // 保守：不声称任何扩展
    put(t, AT_RANDOM, in.random_va);
    put(t, AT_EXECFN, in.execfn_va);
    put(t, AT_NULL,   0);                     // 结束

    return t;
}

} // namespace kernel::vm
