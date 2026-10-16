#include <kernel/vm/core_argblock.hpp>

/**
 * @brief vm 的纯核心：入口栈上那块参数区里的 auxv 表的构造（参见 P0-2）。
 *
 * @resp   把调用方从映象与用户栈上取来的输入，整理成一张固定顺序的 auxv 表；
 *         表内每一项的键值都由输入或常量决定，不做任何判定。
 * @nonresp 没有副作用：不碰内存、不调 arch::。把表真正摆到用户栈上是副作用外壳
 *         （syscall 的 push_arg_block）的事；本模块只算这张表。
 * @onfail 唯一的失败模式是表装不下：`put` 直接停止追加（表退化，但不越界）。
 *         调用方拿到的是一张"少几项"的表 —— 见下面的溢出纪律。
 *
 * @note 为什么这块是硬前置（不是锦上添花）：libc 起动时必读 auxv。
 *       musl 静态起动要 AT_PAGESZ / AT_RANDOM / AT_UID 系 / AT_SECURE / AT_EXECFN；
 *       glibc 静态起动额外要 AT_PHDR / AT_PHNUM / AT_PHENT。旧实现按 psABI 摆到
 *       envp 的 NULL 就停了，后面什么都没有 —— 于是静态 libc 连起动都做不到。
 */
namespace kernel::vm {

namespace {

static_assert(sizeof(Auxv_pair) == 16, "auxv 的每一项是两个 u64");
static_assert(Max_auxv >= 20, "表要装得下全部键 + AT_NULL");

/* 表满就停：宁可少一项，也不越界写调用方的结构。
 * 表本身是调用方栈上的局部值，容量由 Max_auxv 定死，所以溢出是可控的退化
 * 而不是内存破坏（下面的 static_assert 保证正常路径永远到不了这一支）。 */
void put(Auxv_table& t, lib::u64 key, lib::u64 val) noexcept
{
    if (t.count < Max_auxv) {
        t.item[t.count].key = key;
        t.item[t.count].val = val;
        ++t.count;
    }
}

} // namespace

/**
 * @brief 按固定顺序摆出 auxv 表。
 *
 * @param[in] in 全部输入（映象的 phdr/phnum/phent/entry、已摆在用户栈上的
 *               random 与 execfn 的 VA、页大小与时钟频率）。
 * @return 装填好的表；`AT_NULL` 一定出现（除非表被填满，见 @warning）。
 *
 * @pre in 里的 phdr/random_va/execfn_va 若非 0，必须是已经放在用户地址空间里
 *      可访问的地址 —— 本函数只搬数值，不校验也不映射。
 * @post 表以键 AT_NULL 结束，之后没有有效项。
 * @warning 表满时 `put` 静默丢弃后续项；`Max_auxv` 与实装条目数由头文件的
 *          static_assert 把住，正常路径不会触发。
 */
Auxv_table build_auxv(Auxv_inputs const& in) noexcept
{
    Auxv_table t{};

    /* 顺序不重要（内核与 libc 都是逐项扫描到 AT_NULL），但固定顺序让日志/比对可读。 */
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
