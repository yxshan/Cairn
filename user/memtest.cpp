/* 用户程序（V9）：内存系统调用的验收程序。
 *
 * freestanding、无标准库、**无 .bss**（ELF 的 `.bss` 由装载器整页清零兜住，
 * 但链接脚本仍然 `ASSERT` 它为空 —— 少一层依赖）。
 *
 * 这是**用户程序**，不是内核代码 —— 这里的 `reinterpret_cast` 与 ADR-0015 的禁令无关：
 * 那条禁令管的是 `src/` 下的内核代码，`tools/gates.py` 也只扫那里。*/

#include "sys.hpp"

namespace {

void write_mib(u64 mib) noexcept
{
    usr::write_num(mib);
    usr::write_str(" MiB\n");
}

/* ★ L3 的核心：申请 `mib` MiB，**逐字节**写入后**逐字节**校验。 */
bool test_mib(u64 mib) noexcept
{
    const u64 len = mib * 1024 * 1024;
    const i64 a = usr::sys6(usr::Nr_mmap, 0, len, usr::Prot_read | usr::Prot_write,
                            usr::Map_private | usr::Map_anonymous, static_cast<u64>(-1), 0);
    if (a <= 0) { return false; }

    auto* const p = reinterpret_cast<unsigned char*>(static_cast<u64>(a));
    for (u64 i = 0; i < len; ++i) { p[i] = static_cast<unsigned char>(i); }
    for (u64 i = 0; i < len; ++i) {
        if (p[i] != static_cast<unsigned char>(i)) { return false; }
    }
    return usr::sys2(usr::Nr_munmap, static_cast<u64>(a), len) == 0;
}

} // namespace

extern "C" void _start(long argc, char** argv) noexcept
{
    (void)argc; (void)argv;
    /* V8 的判据（同一条证据，程序换了） */
    usr::write_str("hello from U-mode\n");

    /* ① 依次 1 / 16 / 128 MiB —— S6.4 的 V9 判据 */
#if DSH_MEMTEST_FAST
    /* 迭代模式：跳过 128 MiB（最慢的一段）。`make test` 用默认的完整模式。 */
    const u64 sizes[3] = { 1, 16, 16 };
#else
    const u64 sizes[3] = { 1, 16, 128 };
#endif
    for (unsigned k = 0; k < 3; ++k) {
        write_mib(sizes[k]);
        if (!test_mib(sizes[k])) {
            usr::write_str("memtest FAILED\n");
            (void)usr::sys1(usr::Nr_exit, 1);
        }
    }

    /* ② `brk`：成功推一段、读写、再退回 */
    const i64 b0 = usr::sys1(usr::Nr_brk, 0);
    if (b0 <= 0) { usr::write_str("brk query FAILED\n"); (void)usr::sys1(usr::Nr_exit, 2); }

    const i64 b1 = usr::sys1(usr::Nr_brk, static_cast<u64>(b0) + 64 * 1024);
    if (b1 != static_cast<i64>(static_cast<u64>(b0) + 64 * 1024)) {
        usr::write_str("brk grow FAILED\n"); (void)usr::sys1(usr::Nr_exit, 3);
    }
    {
        auto* const hp = reinterpret_cast<unsigned char*>(static_cast<u64>(b0));
        for (u64 i = 0; i < 64 * 1024; ++i) { hp[i] = static_cast<unsigned char>(i); }
        for (u64 i = 0; i < 64 * 1024; ++i) {
            if (hp[i] != static_cast<unsigned char>(i)) {
                usr::write_str("brk rw FAILED\n"); (void)usr::sys1(usr::Nr_exit, 4);
            }
        }
    }
    if (usr::sys1(usr::Nr_brk, static_cast<u64>(b0)) != b0) {
        usr::write_str("brk shrink FAILED\n"); (void)usr::sys1(usr::Nr_exit, 5);
    }

    /* ③ 越界的 `brk` 必须**返回原值**（判据："耗尽时 brk → 原值"）。
     * ★ V14 重排（`vm/addr.hpp`）：堆区间从 `[1 MiB, 4 MiB)` 变成 `[32 MiB, 64 MiB)`
     *   —— 旧的 `+8 MiB` 探针在新布局里**是合法的**，于是这条判据会假失败。
     *   改成 `+64 MiB`：它超出堆区间（32 MiB 宽）⇒ 必须失败，判据的语义不变。 */
    if (usr::sys1(usr::Nr_brk, static_cast<u64>(b0) + 64 * 1024 * 1024) != b0) {
        usr::write_str("brk overshoot FAILED\n"); (void)usr::sys1(usr::Nr_exit, 6);
    }

    /* ④ 装不下的 `mmap` 必须报错（4 GiB > 1 GiB 用户窗口） */
    if (usr::sys6(usr::Nr_mmap, 0, 4ull * 1024 * 1024 * 1024, usr::Prot_read | usr::Prot_write,
                  usr::Map_private | usr::Map_anonymous, static_cast<u64>(-1), 0) >= 0) {
        usr::write_str("mmap overshoot FAILED\n"); (void)usr::sys1(usr::Nr_exit, 7);
    }

    usr::write_str("memtest OK\n");
    (void)usr::sys1(usr::Nr_exit, 0);
    for (;;) { }
}
