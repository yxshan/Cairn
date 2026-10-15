/* ★ F1 的回归验收程序（t8 的 blocker）：**U 态故障必须只杀该进程，不打死内核**。
 *
 * 为什么必须有它（而不是只靠 verify/v14 的探针）：探针不参与 `make test`，
 * 而"用户态一条空指针写就能停掉整个系统"这种缺陷必须有一个**每次 `make test` 都跑**
 * 的门禁。本程序由 `/init` fork+exec+wait，判据只有两条，且都能在缺陷存在时失败：
 *
 *   ① 子进程故意写地址 0（就是 musl `a_crash()` 的那条 `sb zero,0(zero)`）
 *      ⇒ 子进程必须**被信号杀死**（`wait` 状态低 7 位 = 11 = SIGSEGV），
 *        而且父进程**还活着**（能打印这一行本身即证据）；
 *   ② 子进程还会做一次非法指令（`csrrw` 到只读 CSR 之外的非法编码）——
 *      这里用 `.word 0` 造一条非法指令 ⇒ SIGILL(4)；
 *   ③ 修好之前：内核在 ① 就 `PANIC`，日志里既没有本程序的 PASS 行，
 *      `make test` 的 `grep 'PANIC' 计数 = 0` 门禁也会红（双重可失败）。
 *
 * ⚠️ 用户程序不能有 `.bss`（`user.ld` 的 ASSERT）⇒ 计数器用**非零**初值。 */

#include "sys.hpp"

namespace {

int g_fail = -1;

void es(const char* s) noexcept
{
    u64 n = 0;
    while (s[n] != 0) { ++n; }
    (void)usr::sys3(usr::Nr_write, 2, reinterpret_cast<u64>(s), n);
}
void en(i64 v) noexcept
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
void mark(const char* what, bool ok, i64 got) noexcept
{
    es(ok ? "fault: OK " : "fault: FAIL ");
    es(what);
    es(" = ");
    en(got);
    es("\n");
    if (!ok) { ++g_fail; }
}

/* 子进程：一次故意的空指针写（`sb zero,0(zero)` = musl 的 `a_crash()`） */
extern "C" void __attribute__((noinline)) null_store() noexcept
{
    asm volatile("sb zero, 0(zero)" ::: "memory");
    for (;;) { }
}

/* 子进程：一条非法指令（全 0 编码不是合法 RISC-V 指令） */
extern "C" void __attribute__((noinline)) illegal_insn() noexcept
{
    asm volatile(".word 0x00000000" ::: "memory");
    for (;;) { }
}

/* 跑一个"一定会死"的子进程，返回 wait 状态（低 7 位 = 信号号）。 */
[[nodiscard]] i64 kill_self(void (*fn)()) noexcept
{
    const i64 kid = usr::sys0(usr::Nr_clone);
    if (kid < 0) { return -1; }
    if (kid == 0) {
        fn();
        (void)usr::sys1(usr::Nr_exit, 99);      // 不该走到这里
        for (;;) { }
    }
    u64 st = 0;
    (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid), reinterpret_cast<u64>(&st), 0, 0);
    return static_cast<i64>(st);
}

} // namespace

extern "C" void _start(long argc, char** argv) noexcept
{
    (void)argc; (void)argv;
    g_fail = 0;

    es("fault: U 态故障必须只杀该进程（F1）\n");

    /* ① store page fault（写地址 0）⇒ SIGSEGV(11) */
    const i64 s1 = kill_self(&null_store);
    es("fault: 空指针写的 wait 状态 = ");
    en(s1);
    es("\n");
    mark("用户写地址 0 ⇒ 子进程被 SIGSEGV 杀死且内核活着", (s1 & 0x7F) == 11, s1 & 0x7F);

    /* ② 非法指令 ⇒ SIGILL(4)。这一条同时说明 `scause=2` 也走"杀进程"而不是 panic。 */
    const i64 s2 = kill_self(&illegal_insn);
    es("fault: 非法指令的 wait 状态 = ");
    en(s2);
    es("\n");
    mark("用户执行非法指令 ⇒ 子进程被 SIGILL 杀死", (s2 & 0x7F) == 4, s2 & 0x7F);

    /* ③ 内核仍然健康：还能 fork/wait 一个正常的子进程。 */
    const i64 kid = usr::sys0(usr::Nr_clone);
    if (kid == 0) { (void)usr::sys1(usr::Nr_exit, 7); for (;;) { } }
    u64 st = 0;
    (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid), reinterpret_cast<u64>(&st), 0, 0);
    mark("故障之后内核仍能 fork/exit/wait（子进程正常退出码 7）",
         ((st >> 8) & 0xFF) == 7, static_cast<i64>((st >> 8) & 0xFF));

    es(g_fail == 0 ? "fault: 全部判据通过（内核没有被用户故障打死）\n"
                   : "fault: 有判据失败\n");
    (void)usr::sys1(usr::Nr_exit, g_fail == 0 ? 0 : 1);
    for (;;) { }
}
