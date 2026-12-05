#include <kernel/arch/csr.hpp>
#include <kernel/arch/mem.hpp>
#include <kernel/vm/addr.hpp>

/**
 * @brief arch：物理内存与任意虚拟地址的访问原语。
 *
 * @resp   页表项的内存读写、按虚拟地址读写一个字或一小段、从用户地址拷进/拷出、
 *         整页清零与对拷、MMIO 读写、内存与指令缓存屏障、satp 装入、函数地址取整。
 * @nonresp 不决定"该映射哪一页、该分配哪个帧"（那是 vm），不认识任何对象语义
 *         （能力、进程、文件都与本模块无关），也不校验用户指针的合法性。
 * @onfail 这些是硬件原语，没有可返回的失败：地址错就是错用，后果由调用方承担。
 *         唯一的例外式约定见 copy_from_user/copy_to_user —— 它们只负责 SUM，
 *          地址校验必须由调用方先做（vm::user_ok）。
 *
 * @note reinterpret_cast 的豁免点（ADR-0015 §1.5，参见 docs/adr/0015-模块表与门禁的补全.md）：
 *       把物理地址或裸地址变成指针必须用 reinterpret_cast，而它被限死在 src/arch/ 之内；
 *       本文件是唯一允许把地址变成指针的地方，别处出现就会被门禁抓出来。
 *       （src/arch/riscv64/layout.cpp 另有一处，取链接器符号。）
 */
namespace kernel::arch {

namespace {

/* 物理地址转成内核可直接解引用的指针（经直映射窗口）。 */
[[nodiscard]] inline lib::u64* table_ptr(lib::u64 table_pa) noexcept
{
    return reinterpret_cast<lib::u64*>(vm::direct_kva(table_pa));
}

//  已经是内核虚拟地址，直接转指针。与 table_ptr 分开命名，是为了让"传进来的是 PA
// 还是 VA"在这两个入口上就能看出来 —— 这两者混起来是静默的地址错。
[[nodiscard]] inline lib::u64* word_ptr(lib::u64 va) noexcept
{
    return reinterpret_cast<lib::u64*>(va);
}

} // namespace

/**
 * @brief 读一个页表项。
 *
 * @param[in] table_pa 页表帧的物理地址（经直映射访问）。
 * @param[in] index    表内下标，0..Pte_per_table-1。
 * @return 该表项的原始 64 位值（含 A/D/U 等位，调用方自己判）。
 */
lib::u64 pte_load(lib::u64 table_pa, lib::usize index) noexcept
{
    return table_ptr(table_pa)[index];
}

/**
 * @brief 写一个页表项。
 *
 * @param[in] table_pa 页表帧的物理地址。
 * @param[in] index    表内下标。
 * @param[in] value    表项的原始值（由上面的 pte 构造函数拼好）。
 *
 * @warning 规范明确：PTE 必须是单次 8 字节存储，不得拆成"读-改-写两条窄存储" ——
 *          硬件可能在同一个表项上原子地更新 A/D 位，两条窄存储会把它盖掉。
 */
void pte_store(lib::u64 table_pa, lib::usize index, lib::u64 value) noexcept
{
    /* 规范明确：PTE 必须是单次 8 字节存储，不得"读-改-写两条窄存储"。 */
    table_ptr(table_pa)[index] = value;
}

/**
 * @brief 把一整张页表清零。
 *
 * @param[in] table_pa 页表帧的物理地址。
 *
 * @post 全表 512 项都是 0（没有有效项、也没有指向下一级的指针）。
 * @note 新建的页表帧是从帧池复用的，不清零就等于把上一个使用者的随机位当成合法 PTE。
 */
void pte_table_zero(lib::u64 table_pa) noexcept
{
    auto* const t = table_ptr(table_pa);
    for (lib::usize i = 0; i < Pte_per_table; ++i) { t[i] = 0; }
}

/**
 * @brief 往一个内核虚拟地址写 64 位。
 *
 * @param[in] va    内核可直接访问的 VA（不是 PA）。
 * @param[in] value 写入值。
 * @note 用途是验收映射真的生效；正常路径不靠它做数据搬运。
 */
void store_u64(lib::u64 va, lib::u64 value) noexcept { *word_ptr(va) = value; }

/** @brief 从一个内核虚拟地址读 64 位（store_u64 的反向）。 */
lib::u64 load_u64(lib::u64 va) noexcept { return *word_ptr(va); }

//  小宽度存取用 volatile：这些地址可能与设备共享（virtqueue 描述符就是一例），
// 编译器不许把访问合并、省略或缓存在寄存器里。
void store_u8(lib::u64 va, lib::u8 v) noexcept { *reinterpret_cast<volatile lib::u8*>(va) = v; }
void store_u16(lib::u64 va, lib::u16 v) noexcept { *reinterpret_cast<volatile lib::u16*>(va) = v; }
void store_u32(lib::u64 va, lib::u32 v) noexcept { *reinterpret_cast<volatile lib::u32*>(va) = v; }

lib::u8  load_u8(lib::u64 va) noexcept { return *reinterpret_cast<volatile lib::u8*>(va); }
lib::u16 load_u16(lib::u64 va) noexcept { return *reinterpret_cast<volatile lib::u16*>(va); }
lib::u32 load_u32(lib::u64 va) noexcept { return *reinterpret_cast<volatile lib::u32*>(va); }

/**
 * @brief 读写屏障（fence rw, rw）：把之前的写与之后的读写排成一前一后。
 *
 * @post 屏障之前的写对屏障之后的读/写可见（对设备与其它 hart 而言）。
 * @note 设备 DMA 前后必须用它：少了它，写描述符与写 avail->idx 可能被重排，
 *       设备就会读到半个队列。
 */
void fence_rw() noexcept { asm volatile("fence rw, rw" ::: "memory"); }

void fence_io() noexcept { asm volatile("fence iorw, iorw" ::: "memory"); }

/** @brief 读一个 MMIO 字节寄存器（volatile 字节访问）。 */
lib::u8 mmio_read8(lib::u64 va) noexcept { return load_u8(va); }

/**
 * @brief 读一个 MMIO 寄存器（32 位）。
 *
 * @param[in] va 设备的虚拟地址（MMIO 窗口内的 U=0 映射）。
 * @return 寄存器值。
 * @note volatile 是必须的：MMIO 读一次就可能有副作用（清中断标志等），
 *       编译器不许把它省掉或合并。
 */
lib::u32 mmio_read32(lib::u64 va) noexcept
{
    return *reinterpret_cast<volatile lib::u32*>(va);   // 豁免点
}

/** @brief 读一个 MMIO 寄存器（64 位）。 */
lib::u64 mmio_read64(lib::u64 va) noexcept
{
    return *reinterpret_cast<volatile lib::u64*>(va);   // 豁免点
}

/** @brief 写一个 MMIO 寄存器（32 位）。 */
void mmio_write32(lib::u64 va, lib::u32 v) noexcept
{
    *reinterpret_cast<volatile lib::u32*>(va) = v;      // 豁免点
}

/**
 * @brief 指令缓存刷新（fence.i）。
 *
 * @post 此后取指看到的是当前内存里的指令字节。
 * @note 把代码写进内存之后再执行它，必须做一次 —— 否则取到的可能是指令缓存里的旧内容
 *       （信号蹦床页就是这么用的：先写两条指令，再 fence.i，最后映射成可执行）。
 */
void fence_i() noexcept { asm volatile("fence.i" ::: "memory"); }

/**
 * @brief 读当前栈指针。
 *
 * @return 调用瞬间的 sp。
 * @note 唯一的用途是内核栈水位自检（execve 是最深的调用链，sp 落到 trap 栈下界之下
 *       就意味着接下来每次压栈都在静默改写物理相邻的帧）。
 *       读 sp 只能用汇编，而汇编只允许出现在 arch，所以它在这里。
 */
lib::u64 read_sp() noexcept
{
    lib::u64 sp = 0;
    asm volatile("mv %0, sp" : "=r"(sp));
    return sp;
}

/**
 * @brief 从用户地址读 n 字节到内核缓冲。
 *
 * @param[out] dst_bytes 内核侧目标缓冲。
 * @param[in]  uva       用户侧源地址（必须是已经过 user_ok 校验的地址）。
 * @param[in]  n         字节数。
 *
 * @pre 调用方已用 vm::user_ok(uva, n, false) 校验过这段地址。
 * @post 读取期间 sstatus.SUM 被打开，返回时恢复成调用前的值。
 * @warning 本函数只切 SUM，不做任何地址校验：SUM 管的是"U=1 的页能否被 S 模式访问"，
 *          U=0 的内核页本来就允许 S 模式访问 —— 不校验就直捣内核内存。
 */
void copy_from_user(void* dst_bytes, lib::u64 uva, lib::usize n) noexcept
{
    auto* const dst = static_cast<lib::u8*>(dst_bytes);
    const bool was = ((read_sstatus() >> 18) & 1ull) != 0;   // 记住原来的 SUM
    if (!was) { set_sum(true); }
    const auto* const src = reinterpret_cast<const lib::u8*>(uva);   // 豁免点
    for (lib::usize i = 0; i < n; ++i) { dst[i] = src[i]; }
    //  恢复现场，而不是无条件清：SUM 可能是调用方自己有意打开的
    // （验收测试就靠它证明用户映射可读写），无条件清会把调用方的状态改掉。
    if (!was) { set_sum(false); }                            // 恢复，不是无条件清
}

/**
 * @brief 物理帧到物理帧的整页对拷（fork 复制用户页要用）。
 *
 * @param[in] dst_pa 目标帧的物理地址。
 * @param[in] src_pa 源帧的物理地址。
 * @post 目标帧的 PAGE_SIZE 个字节与源帧逐字节相同。
 */
void copy_page_pa(lib::u64 dst_pa, lib::u64 src_pa) noexcept
{
    auto* const d = reinterpret_cast<lib::u8*>(vm::direct_kva(dst_pa));            // 豁免点
    const auto* const s = reinterpret_cast<const lib::u8*>(vm::direct_kva(src_pa));
    for (lib::usize i = 0; i < vm::PAGE_SIZE; ++i) { d[i] = s[i]; }
}

/**
 * @brief 把一整页清零。
 *
 * @param[in] pa 目标帧的物理地址。
 * @post 该页 PAGE_SIZE 个字节全为 0。
 * @note 装载 ELF 的 .bss 尾（memsz > filesz 的那部分）靠这一步；
 *       新分配的用户页也必须清零，否则会把别人的数据交给新进程。
 */
void zero_page_pa(lib::u64 pa) noexcept
{
    auto* const dst = reinterpret_cast<lib::u8*>(vm::direct_kva(pa));   // 豁免点
    for (lib::usize i = 0; i < vm::PAGE_SIZE; ++i) { dst[i] = 0; }
}

/**
 * @brief 把内核缓冲写进用户地址（回写退出状态的那类等待调用要用）。
 *
 * @param[in] uva      用户侧目标地址（必须是已经过 user_ok 校验的地址）。
 * @param[in] src_bytes 内核侧源缓冲。
 * @param[in] n        字节数。
 *
 * @pre 调用方已用 vm::user_ok(uva, n, true) 校验过这段地址（写还要求叶可写）。
 * @post 写期间 sstatus.SUM 被打开，返回时恢复成调用前的值。
 * @warning 同 copy_from_user：本函数不校验地址。
 */
void copy_to_user(lib::u64 uva, const void* src_bytes, lib::usize n) noexcept
{
    const auto* const src = static_cast<const lib::u8*>(src_bytes);
    const bool was = ((read_sstatus() >> 18) & 1ull) != 0;   // 记住原来的 SUM
    if (!was) { set_sum(true); }
    auto* const dst = reinterpret_cast<lib::u8*>(uva);       // 豁免点
    for (lib::usize i = 0; i < n; ++i) { dst[i] = src[i]; }
    if (!was) { set_sum(false); }                            // 恢复，不是无条件清
}

/**
 * @brief 把内核内存里的 n 字节复制到物理地址 pa（经直映射）。
 *
 * @param[in] pa  目标帧的物理地址。
 * @param[in] src 内核侧源缓冲。
 * @param[in] n   字节数。
 * @note 装载用户程序时用它把段内容直接写进刚分配的帧 —— 那时该帧还没有虚拟映射。
 */
void copy_to_pa(lib::u64 pa, const lib::u8* src, lib::usize n) noexcept
{
    auto* const dst = reinterpret_cast<lib::u8*>(vm::direct_kva(pa));   // 豁免点
    for (lib::usize i = 0; i < n; ++i) { dst[i] = src[i]; }
}

/**
 * @brief 函数地址转整数。
 *
 * @param[in] fn 函数指针。
 * @return 该函数在地址空间里的数值地址。
 * @note 布置"执行体的初始栈"时要把入口铺到栈上，而函数指针转整数同样需要
 *       reinterpret_cast，所以它只能在这里。
 */
lib::u64 fn_addr(void (*fn)()) noexcept
{
    return reinterpret_cast<lib::u64>(fn);   // ADR-0015 豁免点
}

/**
 * @brief 装入 satp（vm 决定装哪张表，arch 执行装入）。
 *
 * @param[in] root_pa 根页表帧的物理地址。
 *
 * @post satp 指向该根表，且已做全量 TLB 刷新。
 * @note 换根表之后所有非全局的旧 TLB 条目都失效，不刷就可能继续用旧映射执行。
 */
void install_satp(lib::u64 root_pa) noexcept
{
    write_satp(make_satp(root_pa));
    sfence_vma_all();
}

/**
 * @brief 开关 sstatus.SUM：允许 S 模式访问 U=1 的页。
 *
 * @param[in] enabled true 打开、false 关闭。
 * @post sstatus.SUM 等于 enabled。
 * @note v1 只在验收测试里临时打开，用来证明用户映射也可读写；正常运行路径不开
 *       （否则内核就能越过 U 位）。copy_from_user/copy_to_user 会临时打开并恢复。
 */
void set_sum(bool enabled) noexcept
{
    constexpr lib::u64 k_sum = 1ull << 18;
    if (enabled) { asm volatile("csrs sstatus, %0" ::"r"(k_sum) : "memory"); }
    else         { asm volatile("csrc sstatus, %0" ::"r"(k_sum) : "memory"); }
}

} // namespace kernel::arch
