/** @brief F1 的回归验收程序：U 态故障必须只杀该进程，不打死内核（t8 的 blocker，@see docs/v1/子代理-t8-独立验证.md）。
 * @resp    跑两个"一定会死"的子进程并检查 wait 状态：① 故意写地址 0 应当得到 SIGSEGV(11)；
 *          ② 执行一条非法指令（`.word 0`）应当得到 SIGILL(4)；③ 之后内核还得能 fork/exit/wait。
 * @nonresp 不测别的系统调用语义（那是 `b3` 的事）；不自己 fork —— 本程序由 `/init` fork+exec+wait 起来。
 * @onfail  任一判据不成立就打印 `fault: FAIL` 行并以非 0 退出码结束。内核侧若被用户故障打死，
 *          日志里既没有 PASS 行、`grep 'PANIC' 计数 = 0` 那条门禁也会红（双重可失败）。
 * @note    为什么必须有它，而不是只靠 `verify/v14` 的探针：探针不参与 `make test`，
 *          而"用户态一条空指针写就能停掉整个系统"这种缺陷必须有一个每次都跑的门禁。
 * @note    ① 的两半缺一不可：子进程必须被信号杀死（`wait` 状态低 7 位 == 11），
 *          而且父进程还活着 —— 父进程能打印出那一行本身即证据。
 * @note    ① 的空指针写就是 musl `a_crash()` 的那条 `sb zero,0(zero)`；
 *          ② 原本的想法是 `csrrw` 到只读 CSR 之外的非法编码，最后用 `.word 0`（全 0 不是合法 RISC-V 指令），不依赖 CSR 细节。
 * @note    ② 顺带说明 `scause=2`（非法指令）也走"杀进程"而不是 panic。
 * @warning 修好之前内核在 ① 就 `PANIC`，所以本程序同时被两条独立门禁盯着（见 @onfail）。
 * @warning 用户程序不能有 `.bss`（`user.ld` 的 ASSERT 钉住），因此计数器必须用非零初值，再在 `_start` 里复位。
 * @see     docs/v1/子代理-t8-独立验证.md */
#include "sys.hpp"

namespace {
// 失败计数（最终也当退出码）：初值故意非零 —— 零初始化会落 `.bss`，而用户程序不能有 `.bss`。
int g_fail = -1;
// es / en：最小输出工具，一律写 fd 2（stderr）—— 这样本程序的判据行不会混进 stdout 的输出里。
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
// 为什么是 noinline：这两个函数要作为函数指针传进 `kill_self`，必须真的作为函数存在。
// 第一个"必死动作"：空指针写 —— 就是 musl `a_crash()` 里的那条 `sb zero,0(zero)`。
extern "C" void __attribute__((noinline)) null_store() noexcept
{
    asm volatile("sb zero, 0(zero)" ::: "memory");
    for (;;) { }
}
// 第二个"必死动作"：一条非法指令（全 0 编码不是合法 RISC-V 指令），用来把 scause=2 也钉住。
// 与空指针写分成两个函数：两条 scause 各自独立可判，一条坏了不会掩盖另一条。
extern "C" void __attribute__((noinline)) illegal_insn() noexcept
{
    asm volatile(".word 0x00000000" ::: "memory");
    for (;;) { }
}
// @brief 跑一个"一定会死"的子进程，返回它的 wait 状态（低 7 位 = 信号号）；负值表示 clone 失败。
// @pre   `fn` 必须真的触发故障：否则子进程会走到 `exit(99)`，判据照样失败（不会静默通过）。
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
// @brief 入口：依次跑两条"一定会死"的子进程 + 一条正常子进程，逐条打印实测值与 OK/FAIL。
extern "C" void _start(long argc, char** argv) noexcept
{
    (void)argc; (void)argv;
    g_fail = 0;
// 先复位再干活：初值非零只是为了不落 `.bss`，"有没有失败"从这个点开始算。
    es("fault: U 态故障必须只杀该进程（F1）\n");
// 每条判据都单独 fork 一个子进程：死掉一个不会带走后面的判据，也把"父进程还活着"反复证明一遍。
    // ① 子进程写地址 0：必须被 SIGSEGV(11) 杀死（wait 状态低 7 位 == 11）。
    const i64 s1 = kill_self(&null_store);
    es("fault: 空指针写的 wait 状态 = ");
    en(s1);
    es("\n");
    mark("用户写地址 0 ⇒ 子进程被 SIGSEGV 杀死且内核活着", (s1 & 0x7F) == 11, s1 & 0x7F);
// 子进程真的死了之后本进程还能往下走：这一行能打印出来，就是"内核没被带走"的另一半证据。
    // ② 子进程执行非法指令：必须被 SIGILL(4) 杀死（scause=2 也走"杀进程"而不是 panic）。
    const i64 s2 = kill_self(&illegal_insn);
    es("fault: 非法指令的 wait 状态 = ");
    en(s2);
    es("\n");
    mark("用户执行非法指令 ⇒ 子进程被 SIGILL 杀死", (s2 & 0x7F) == 4, s2 & 0x7F);
// 前两条靠信号编号识别；这一条换个角度：内核的调度、收尸、退出码传递全都还正常。
    // ③ 内核仍然健康：还能 fork/exit/wait 一个正常的子进程。
    const i64 kid = usr::sys0(usr::Nr_clone);
    if (kid == 0) { (void)usr::sys1(usr::Nr_exit, 7); for (;;) { } }
    u64 st = 0;
    (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid), reinterpret_cast<u64>(&st), 0, 0);
    mark("故障之后内核仍能 fork/exit/wait（子进程正常退出码 7）",
         ((st >> 8) & 0xFF) == 7, static_cast<i64>((st >> 8) & 0xFF));
// 汇总：三条判据都过才以 0 退出；`make test` 认的是这一行与那个退出码。
    es(g_fail == 0 ? "fault: 全部判据通过（内核没有被用户故障打死）\n"
                   : "fault: 有判据失败\n");
    (void)usr::sys1(usr::Nr_exit, g_fail == 0 ? 0 : 1);
    for (;;) { }
}
