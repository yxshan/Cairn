/**
 * @brief 复核探针（独立验证那一轮）共用的最小工具：不属于被复核方交付物的一部分。
 *
 * 放在这里而不是 `user/sys.hpp`：`user/` 是被测实现的一部分，复核工具不该往里加东西。
 * 只用 `user/sys.hpp` 的 ecall 包装（那是 ABI 事实，不是被测逻辑）。
 *
 * ⚠️ 用户程序不能有 `.bss`（`user.ld` 的 ASSERT）则 计数器用非零初值（落 .data），
 *    `_start` 里再复位成 0。
 *
 * @resp    给独立探针提供最小工具：输出、十六进制转储、系统调用包装的形状、进程等待。
 * @nonresp 不做任何判据，也不碰被测逻辑（`user/` 里的一行都不加）。
 * @onfail  工具本身不返回失败：探针把"内核行为不对"记成一行日志并计入自己的判据。
 */
#ifndef V14V_PROBE_HPP
#define V14V_PROBE_HPP

#include "sys.hpp"

namespace v14v {

/* ---------------- 输出 ---------------- */

inline void es(const char* s) noexcept
{
    u64 n = 0;
    while (s[n] != 0) { ++n; }
    (void)usr::sys3(usr::Nr_write, 2, reinterpret_cast<u64>(s), n);
}

inline void en(i64 v) noexcept
{
    char buf[24] = {};
    unsigned k = 0;
    u64 u = (v < 0) ? static_cast<u64>(-v) : static_cast<u64>(v);
    if (v < 0) { buf[k++] = '-'; }
    if (u == 0) { buf[k++] = '0'; }
    char tmp[24] = {};
    unsigned t = 0;
    while (u > 0) { tmp[t++] = static_cast<char>('0' + (u % 10)); u /= 10; }
    while (t > 0) { buf[k++] = tmp[--t]; }
    (void)usr::sys3(usr::Nr_write, 2, reinterpret_cast<u64>(buf), k);
}

inline int g_total = -1;
inline int g_fails = -1;

inline void mark(const char* name, bool ok, i64 got) noexcept
{
    ++g_total;
    es(ok ? "V14V PASS " : "V14V FAIL ");
    es(name);
    es(" = ");
    en(got);
    es("\n");
    if (!ok) { ++g_fails; }
}

inline void info(const char* name, i64 got) noexcept
{
    es("V14V INFO ");
    es(name);
    es(" = ");
    en(got);
    es("\n");
}

/* ---------------- 基础工具 ---------------- */

inline u32 rd32(const u8* p) noexcept
{
    return static_cast<u32>(p[0]) | (static_cast<u32>(p[1]) << 8) |
           (static_cast<u32>(p[2]) << 16) | (static_cast<u32>(p[3]) << 24);
}

inline u64 rd64(const u8* p) noexcept
{
    u64 v = 0;
    for (int i = 7; i >= 0; --i) { v = (v << 8) | p[i]; }
    return v;
}

inline bool streq(const char* a, const char* b) noexcept
{
    for (unsigned i = 0;; ++i) {
        if (a[i] != b[i]) { return false; }
        if (a[i] == 0) { return true; }
    }
}

/* 内核直映射窗口里的地址（`vm::DIRECT_BASE + 0x8020_0000`）—— 用作"恶意指针"。 */
inline constexpr u64 Kernel_va   = 0xFFFF'FFC0'8020'0000ull;
/* 用户窗口内、谁也没映射过的地址 */
inline constexpr u64 Unmapped_va = 0x0000'0000'0090'0000ull;

/* ---------------- fork + exec + wait ---------------- */

/* 返回子进程的退出码；(status>>8)&0xFF。子进程 execve 失败 则 253；clone 失败 则 -1。 */
inline i64 run_exec(const char* path, char* const* argv) noexcept
{
    const i64 kid = usr::sys0(usr::Nr_clone);
    if (kid < 0) {
        /*  槽位泄漏（`tcb.cpp:21-23` + `sched.hpp` 的 Max_entities）会让 clone
         *   在某一次之后开始失败；必须显式报出来，否则会被误读成"applet 失败了"。 */
        es("V14V FAIL clone 失败（执行体槽位耗尽？）= ");
        en(kid);
        es("\n");
        ++g_total;
        ++g_fails;
        return -1;
    }
    if (kid == 0) {
        (void)usr::sys4(usr::Nr_execve, reinterpret_cast<u64>(path),
                        reinterpret_cast<u64>(argv), 0, 0);
        es("V14V: child execve FAILED for ");
        es(path);
        es("\n");
        (void)usr::sys1(usr::Nr_exit_group, 253);
        for (;;) { }
    }
    u64 st = 0;
    (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid),
                    reinterpret_cast<u64>(&st), 0, 0);
    return static_cast<i64>((st >> 8) & 0xFF);
}

/* `busybox <a1> [a2] [a3] [a4]`。返回退出码。 */
inline i64 run_busybox(const char* a1, const char* a2, const char* a3,
                       const char* a4) noexcept
{
    char b0[8] = { 'b', 'u', 's', 'y', 'b', 'o', 'x', 0 };
    char buf[4][96] = {};
    const char* src[4] = { a1, a2, a3, a4 };
    char* av[7] = { b0, 0, 0, 0, 0, 0, 0 };
    unsigned n = 1;
    for (unsigned i = 0; i < 4; ++i) {
        if (src[i] == 0) { break; }
        unsigned k = 0;
        while (src[i][k] != 0 && k < 95) { buf[i][k] = src[i][k]; ++k; }
        buf[i][k] = 0;
        av[n++] = buf[i];
    }
    return run_exec("/bin/busybox", av);
}

inline i64 run_sh(const char* script) noexcept
{
    return run_busybox("sh", "-c", script, 0);
}

inline void begin(const char* title) noexcept
{
    g_total = 0;
    g_fails = 0;
    es("V14V: ==== verifier t8 独立探针开始（");
    es(title);
    es("）====\n");
}

[[nodiscard]] inline int finish() noexcept
{
    es("V14V DONE checks=");
    en(g_total);
    es(" fails=");
    en(g_fails);
    es("\n");
    return g_fails == 0 ? 0 : 1;
}

} // namespace v14v

#endif
