/* ★ t11 的独立探针：**直接检验"用户新页已清零"这件事本身**（F2 的根因）。
 *
 * 为什么必须有它：t10 用"探针不再崩"来支持"根因是帧未清零"，那只是**相关性**。
 * 这一条把根因变成**可判别的因果检验** —— 把帧用过、还回去、再拿回来，逐字节读：
 * 必须全是 0（POSIX：`mmap(MAP_ANONYMOUS)` 与 `brk` 增长都保证零页）。
 * 帧池是 first-fit（`phys.cpp` 的 `alloc_frame` = 取最低的空闲帧）⇒ 刚还回去的帧
 * **一定**会被下一次分配拿到 ⇒ 这条判据真的在测"复用帧被清零"，不是空转。
 *
 * 覆盖：
 *   ① `mmap` 一批页 → 全部写 0xAA → `munmap` → 再 `mmap` 同量 → 必须全 0；
 *   ② `brk` 增长 → 写 0xAA → 退回 → 再增长 → 必须全 0；
 *   ③ 对照：**全新**的 mmap 也必须全 0（若这条也红，说明连"第一次"都不保证）。
 *
 * ⚠️ 用户程序不能有 `.bss`（`user.ld` 的 ASSERT）⇒ 计数器用非零初值。 */

#include "probe.hpp"

using namespace v14v;

namespace {

constinit int g_dirty = -1;      /* 非零初值 ⇒ 落 .data */

/* 把 `[p, p+len)` 里非零字节的个数数出来（0 = 全零）。 */
[[nodiscard]] u64 count_nonzero(const u8* p, u64 len) noexcept
{
    u64 n = 0;
    for (u64 i = 0; i < len; ++i) { if (p[i] != 0) { ++n; } }
    return n;
}

void dirty_fill(u8* p, u64 len, u8 v) noexcept
{
    for (u64 i = 0; i < len; ++i) { p[i] = v; }
}

} // namespace

extern "C" void _start(long argc, char** argv) noexcept
{
    (void)argc; (void)argv;
    begin("探针 ZERO：用户新页必须全零（F2 的根因，t11 独立检验）");
    g_dirty = 0xAA;

    constexpr u64 kPages = 32;                 /* 128 KiB：跨多个帧，复用必然发生 */
    constexpr u64 kLen   = kPages * 4096;

    /* ---- ③ 对照：全新的 mmap 必须全零 ---- */
    const i64 fresh = usr::sys6(usr::Nr_mmap, 0, kLen,
                                usr::Prot_read | usr::Prot_write,
                                usr::Map_private | usr::Map_anonymous,
                                static_cast<u64>(-1), 0);
    if (fresh <= 0) { mark("mmap 成功", false, fresh); }
    else {
        const u64 nz = count_nonzero(reinterpret_cast<const u8*>(fresh), kLen);
        mark("全新 mmap 的页全零（第一次分配的对照组）", nz == 0, static_cast<i64>(nz));
        /* 弄脏它，然后还回去 */
        dirty_fill(reinterpret_cast<u8*>(fresh), kLen, static_cast<u8>(g_dirty));
        const u64 nz2 = count_nonzero(reinterpret_cast<const u8*>(fresh), kLen);
        mark("弄脏之后确实不是零（否则上一条是空转）", nz2 == kLen, static_cast<i64>(nz2));
        const i64 mu = usr::sys2(usr::Nr_munmap, static_cast<u64>(fresh), kLen);
        mark("munmap 成功", mu == 0, mu);
    }

    /* ---- ① mmap 复用：还回去的帧再拿到时必须是零 ---- */
    {
        const i64 again = usr::sys6(usr::Nr_mmap, 0, kLen,
                                    usr::Prot_read | usr::Prot_write,
                                    usr::Map_private | usr::Map_anonymous,
                                    static_cast<u64>(-1), 0);
        if (again <= 0) { mark("第二次 mmap 成功", false, again); }
        else {
            const u64 nz = count_nonzero(reinterpret_cast<const u8*>(again), kLen);
            mark("复用 mmap 的页全零（刚还回去的帧被清过）", nz == 0, static_cast<i64>(nz));
            (void)usr::sys2(usr::Nr_munmap, static_cast<u64>(again), kLen);
        }
    }

    /* ---- ② brk 复用：增长出来的页也必须零 ---- */
    {
        const i64 b0 = usr::sys1(usr::Nr_brk, 0);
        if (b0 <= 0) { mark("brk 查询成功", false, b0); }
        else {
            constexpr u64 kGrow = 64 * 1024;               /* 16 页 */
            const i64 b1 = usr::sys1(usr::Nr_brk, static_cast<u64>(b0) + kGrow);
            if (b1 != b0 + static_cast<i64>(kGrow)) { mark("brk 增长成功", false, b1); }
            else {
                auto* const hp = reinterpret_cast<u8*>(static_cast<u64>(b0));
                const u64 nz_fresh = count_nonzero(hp, kGrow);
                mark("brk 首次增长的页全零", nz_fresh == 0, static_cast<i64>(nz_fresh));
                dirty_fill(hp, kGrow, static_cast<u8>(g_dirty));
                /* 退回原断点（帧回到池里），再增长回来 */
                (void)usr::sys1(usr::Nr_brk, static_cast<u64>(b0));
                const i64 b2 = usr::sys1(usr::Nr_brk, static_cast<u64>(b0) + kGrow);
                if (b2 != b0 + static_cast<i64>(kGrow)) { mark("brk 再增长成功", false, b2); }
                else {
                    const u64 nz = count_nonzero(hp, kGrow);
                    mark("复用 brk 的页全零（刚还回去的帧被清过）", nz == 0, static_cast<i64>(nz));
                }
            }
        }
    }

    const int rc = finish();
    (void)usr::sys1(usr::Nr_exit, static_cast<u64>(rc));
    for (;;) { }
}
