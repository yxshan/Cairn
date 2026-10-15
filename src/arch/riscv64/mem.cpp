#include <kernel/arch/csr.hpp>
#include <kernel/arch/mem.hpp>
#include <kernel/vm/addr.hpp>

/* ⚠️ ADR-0015 §1.5 登记的 `reinterpret_cast` 豁免点（`src/arch/` 之内）。
 * 本文件是**唯一**允许把地址变成指针的地方；别处出现就会被门禁抓出来。
 * （`src/arch/riscv64/layout.cpp` 另有一处，取链接器符号。）*/

namespace kernel::arch {

namespace {

/* 物理地址 → 内核可直接解引用的指针（经直映射窗口）。 */
[[nodiscard]] inline lib::u64* table_ptr(lib::u64 table_pa) noexcept
{
    return reinterpret_cast<lib::u64*>(vm::direct_kva(table_pa));
}

[[nodiscard]] inline lib::u64* word_ptr(lib::u64 va) noexcept
{
    return reinterpret_cast<lib::u64*>(va);
}

} // namespace

lib::u64 pte_load(lib::u64 table_pa, lib::usize index) noexcept
{
    return table_ptr(table_pa)[index];
}

void pte_store(lib::u64 table_pa, lib::usize index, lib::u64 value) noexcept
{
    /* 规范明确：PTE 必须是**单次 8 字节存储**，不得"读-改-写两条窄存储"。 */
    table_ptr(table_pa)[index] = value;
}

void pte_table_zero(lib::u64 table_pa) noexcept
{
    auto* const t = table_ptr(table_pa);
    for (lib::usize i = 0; i < Pte_per_table; ++i) { t[i] = 0; }
}

void store_u64(lib::u64 va, lib::u64 value) noexcept { *word_ptr(va) = value; }

lib::u64 load_u64(lib::u64 va) noexcept { return *word_ptr(va); }

void store_u8(lib::u64 va, lib::u8 v) noexcept { *reinterpret_cast<volatile lib::u8*>(va) = v; }
void store_u16(lib::u64 va, lib::u16 v) noexcept { *reinterpret_cast<volatile lib::u16*>(va) = v; }
void store_u32(lib::u64 va, lib::u32 v) noexcept { *reinterpret_cast<volatile lib::u32*>(va) = v; }

lib::u8  load_u8(lib::u64 va) noexcept { return *reinterpret_cast<volatile lib::u8*>(va); }
lib::u16 load_u16(lib::u64 va) noexcept { return *reinterpret_cast<volatile lib::u16*>(va); }
lib::u32 load_u32(lib::u64 va) noexcept { return *reinterpret_cast<volatile lib::u32*>(va); }

void fence_rw() noexcept { asm volatile("fence rw, rw" ::: "memory"); }

lib::u32 mmio_read32(lib::u64 va) noexcept
{
    return *reinterpret_cast<volatile lib::u32*>(va);   // 豁免点
}

lib::u64 mmio_read64(lib::u64 va) noexcept
{
    return *reinterpret_cast<volatile lib::u64*>(va);   // 豁免点
}

void mmio_write32(lib::u64 va, lib::u32 v) noexcept
{
    *reinterpret_cast<volatile lib::u32*>(va) = v;      // 豁免点
}

void fence_i() noexcept { asm volatile("fence.i" ::: "memory"); }

lib::u64 read_sp() noexcept
{
    lib::u64 sp = 0;
    asm volatile("mv %0, sp" : "=r"(sp));
    return sp;
}

void copy_from_user(void* dst_bytes, lib::u64 uva, lib::usize n) noexcept
{
    auto* const dst = static_cast<lib::u8*>(dst_bytes);
    const bool was = ((read_sstatus() >> 18) & 1ull) != 0;   // 记住原来的 SUM
    if (!was) { set_sum(true); }
    const auto* const src = reinterpret_cast<const lib::u8*>(uva);   // 豁免点
    for (lib::usize i = 0; i < n; ++i) { dst[i] = src[i]; }
    if (!was) { set_sum(false); }                            // **恢复**，不是无条件清
}

void copy_page_pa(lib::u64 dst_pa, lib::u64 src_pa) noexcept
{
    auto* const d = reinterpret_cast<lib::u8*>(vm::direct_kva(dst_pa));            // 豁免点
    const auto* const s = reinterpret_cast<const lib::u8*>(vm::direct_kva(src_pa));
    for (lib::usize i = 0; i < vm::PAGE_SIZE; ++i) { d[i] = s[i]; }
}

void zero_page_pa(lib::u64 pa) noexcept
{
    auto* const dst = reinterpret_cast<lib::u8*>(vm::direct_kva(pa));   // 豁免点
    for (lib::usize i = 0; i < vm::PAGE_SIZE; ++i) { dst[i] = 0; }
}

void copy_to_user(lib::u64 uva, const void* src_bytes, lib::usize n) noexcept
{
    const auto* const src = static_cast<const lib::u8*>(src_bytes);
    const bool was = ((read_sstatus() >> 18) & 1ull) != 0;   // 记住原来的 SUM
    if (!was) { set_sum(true); }
    auto* const dst = reinterpret_cast<lib::u8*>(uva);       // 豁免点
    for (lib::usize i = 0; i < n; ++i) { dst[i] = src[i]; }
    if (!was) { set_sum(false); }                            // **恢复**，不是无条件清
}

void copy_to_pa(lib::u64 pa, const lib::u8* src, lib::usize n) noexcept
{
    auto* const dst = reinterpret_cast<lib::u8*>(vm::direct_kva(pa));   // 豁免点
    for (lib::usize i = 0; i < n; ++i) { dst[i] = src[i]; }
}

lib::u64 fn_addr(void (*fn)()) noexcept
{
    return reinterpret_cast<lib::u64>(fn);   // ADR-0015 豁免点
}

void install_satp(lib::u64 root_pa) noexcept
{
    write_satp(make_satp(root_pa));
    sfence_vma_all();
}

void set_sum(bool enabled) noexcept
{
    constexpr lib::u64 k_sum = 1ull << 18;
    if (enabled) { asm volatile("csrs sstatus, %0" ::"r"(k_sum) : "memory"); }
    else         { asm volatile("csrc sstatus, %0" ::"r"(k_sum) : "memory"); }
}

} // namespace kernel::arch
