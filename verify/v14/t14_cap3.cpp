/* ★ t14（verifier）：把 `t14_writer` 里那个 -24（-EMFILE）**缩到最小**（去掉 exec、去掉 dump）。
 * 三轮完全相同的操作：pipe2 → fork → 子进程 `dup3(管道写端, 1, 0)` → 报告返回值 → 退出。
 * 如果第 2 轮起就失败，说明**第一次 fork/子进程退出**改变了后续进程的能力状态。
 * 报告一律走 fd 0（控制台）—— 子进程的 fd 1 会被 dup3 改成管道。
 * ⚠️ 用户程序不能有 .bss。 */

#include "probe.hpp"

using namespace v14v;

extern "C" void _start(long argc, char** argv) noexcept
{
    (void)argc;
    (void)argv;
    begin("探针 T14-CAP3：-EMFILE 的最小复现（无 exec）");

    for (int round = 1; round <= 4; ++round) {
        u32 pfd[2] = { 0, 0 };
        if (usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(pfd), 0) != 0) {
            (void)usr::sys3(usr::Nr_write, 0, reinterpret_cast<u64>("pipe2 FAIL\n"), 11);
            break;
        }
        const i64 kid = usr::sys0(usr::Nr_clone);
        if (kid == 0) {
            const i64 r = usr::sys3(usr::Nr_dup3, static_cast<u64>(pfd[1]), 1, 0);
            /* 报告：轮次 + dup3 的完整返回值 + fd 1 是否还在（走 fd 0） */
            char msg[32] = {};
            msg[0] = 'R';
            msg[1] = static_cast<char>('0' + round);
            msg[2] = ' ';
            msg[3] = 'd'; msg[4] = 'u'; msg[5] = 'p'; msg[6] = '3'; msg[7] = '=';
            unsigned n = 8;
            i64 v = r;
            if (v < 0) { msg[n++] = '-'; v = -v; }
            char tmp[12] = {};
            unsigned t = 0;
            if (v == 0) { tmp[t++] = '0'; }
            while (v > 0) { tmp[t++] = static_cast<char>('0' + (v % 10)); v /= 10; }
            while (t > 0) { msg[n++] = tmp[--t]; }
            msg[n++] = ' ';
            msg[n++] = 'f';
            msg[n++] = 'd';
            msg[n++] = '1';
            msg[n++] = '=';
            const i64 g = usr::sys3(usr::Nr_fcntl, 1, 1 /*F_GETFD*/, 0);
            i64 gv = g;
            if (gv < 0) { msg[n++] = '-'; gv = -gv; }
            if (gv == 0) { msg[n++] = '0'; }
            t = 0;
            char tmp2[12] = {};
            while (gv > 0) { tmp2[t++] = static_cast<char>('0' + (gv % 10)); gv /= 10; }
            while (t > 0) { msg[n++] = tmp2[--t]; }
            msg[n++] = '\n';
            (void)usr::sys3(usr::Nr_write, 0, reinterpret_cast<u64>(msg), n);
            (void)usr::sys1(usr::Nr_exit, 0);
            for (;;) { }
        }
        u64 st = 0;
        (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid), reinterpret_cast<u64>(&st), 0, 0);
        (void)usr::sys1(usr::Nr_close, static_cast<u64>(pfd[0]));
        (void)usr::sys1(usr::Nr_close, static_cast<u64>(pfd[1]));
    }

    {
        const i64 kid = usr::sys0(usr::Nr_clone);
        if (kid == 0) { (void)usr::sys1(usr::Nr_exit, 0); for (;;) { } }
        u64 st = 0;
        (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid), reinterpret_cast<u64>(&st), 0, 0);
    }

    const int rc = finish();
    (void)usr::sys1(usr::Nr_exit, static_cast<u64>(rc));
    for (;;) { }
}
