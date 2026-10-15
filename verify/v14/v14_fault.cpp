/* ★ verifier t8 的独立探针 D：**用户态出错时的内核行为**（由实测发现，不是预设）。
 *
 * 起因：探针 A 里 `busybox sh -c 'echo hi > /v14v-out'` 把内核打死了：
 *       `EXCEPTION scause=0xf stval=0x0 sepc=0xac1d8 spp=0` + `PANIC: unhandled exception in S-mode`。
 *       而 0xac1d8 那条指令是 `sb zero,0(zero)` —— musl 的 `a_crash()`（**故意**的空指针写，
 *       Linux 上表现为 SIGSEGV 杀进程，不会打死系统）。
 *
 * 这个探针做两件事，顺序刻意如此：
 *   ① **最小复现**：子进程执行一次 `*(volatile u64*)0 = 0`。正确行为 = 子进程被 SIGSEGV
 *      杀掉、父进程照常继续（`wait` 状态低 7 位 = 11）。内核 panic ⇒ 用户名下的
 *      NULL 写就能打死整个系统（`trap.cpp` 只处理中断与 `ecall`，其余一律 panic）。
 *   ② 若 ① 没能打死内核，再跑 busybox 的重定向，看它是否复现同一条路径。
 *
 * 期望：① 之后父进程仍能打印 PASS。实测若看到 PANIC ⇒ 这条判据 FAIL（阻塞项）。
 */

#include "probe.hpp"

using namespace v14v;

namespace {

/* 子进程：一次故意的空指针写（`musl` 的 `a_crash()` 就是这条 `sb zero,0(zero)`）。 */
extern "C" void __attribute__((noinline)) v14v_null_store() noexcept
{
    asm volatile("sb zero, 0(zero)\n\tebreak\n" ::: "memory");
    for (;;) { }
}

void check_user_null_fault() noexcept
{
    const i64 kid = usr::sys0(usr::Nr_clone);
    if (kid < 0) { mark("clone 成功", false, kid); return; }
    if (kid == 0) {
        es("V14V INFO 子进程：现在写地址 0（musl 的 a_crash 指令）\n");
        v14v_null_store();
        es("V14V FAIL 子进程：a_crash 之后居然活着（不该发生）\n");
        (void)usr::sys1(usr::Nr_exit, 98);
        for (;;) { }
    }
    u64 st = 0;
    (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid), reinterpret_cast<u64>(&st), 0, 0);
    es("V14V INFO 父进程还活着 ⇒ 内核没有因为用户的空指针写而死；wait 状态 = ");
    en(static_cast<i64>(st));
    es("\n");
    /* 低 7 位 = 信号号（musl 期望：11 = SIGSEGV，或 6 = SIGABRT） */
    mark("用户的空指针写让**内核活下来**、只杀掉那个进程",
         (st & 0x7F) != 0 && static_cast<i64>((st >> 8) & 0xFF) == 0, static_cast<i64>(st));
}

} // namespace

extern "C" void _start(long argc, char** argv) noexcept
{
    (void)argc;
    (void)argv;
    begin("探针 D：用户态出错时的内核行为");

    check_user_null_fault();

    /* ② 只有 ① 活下来才会走到这里 */
    const i64 rd = run_sh("echo hi > /v14v-out || exit 5");
    mark("busybox sh 的 \"> 不存在的文件\" 不打死内核（P0-4 未做 ⇒ 应回非 0）", rd == 5, rd);

    const int rc = finish();
    (void)usr::sys1(usr::Nr_exit, static_cast<u64>(rc));
    for (;;) { }
}
