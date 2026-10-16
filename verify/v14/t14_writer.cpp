/**
 * @brief 决定性探针：`dup3` 之后 `execve`，哪些 fd 活下来了？
 *
 * 起因（我自己的观测，原始日志是下面这两份；`@see` 给出它们的确切路径）：
 *   `t14_capture.log`
 *   `t14_writer.log`
 * @see docs/v1/t14-raw/t14_capture.log
 * @see docs/v1/t14-raw/t14_writer.log
 *   E1 = `dup3(pipe_w, 1)` 之后 execve 则 exec 出来的映像 `write(1)` = 2（父进程读到 "WW"）；
 *   E2 = 上面再加一次 `dup3(1, 2)` 之后 execve 则 exec 出来的映像 `write(fd1)` = -9、
 *        `fcntl(1, F_GETFD)` = -9（fd 1 的槽位没了）。
 * 而 `dup3(1,2)` 正是 musl 的 `dup2(1,2)`（= shell 的 `2>&1`）—— 若它真的会在 execve 时
 * 吃掉 fd 1，那是"busybox 的 `2>&1` + exec"级别的问题。
 *
 * 这条探针把 exec 出来的映像的 fd 0..7 状态全打出来（报告走 fd 2），四种形状对照：
 *   E1 `dup3(w,1)`              E2 `dup3(w,1)` + `dup3(1,2)`
 *   E3 只 `dup3(1,2)`           E4 `dup3(w,1)` + `dup3(2,1)`
 * ⚠️ 用户程序不能有 .bss。
 *
 * @resp    决定性探针：`dup3` 之后再 `execve`，哪些 fd 活下来了（E1 只 dup 到 fd 1，E2 再 `dup3(1,2)`）。
 * @nonresp 不解释 musl 的 `dup2` 实现；只报 exec 出来的映像看到的 fd 状态。
 * @onfail  若 `dup3(1,2)` 之后 execve 吃掉了 fd 1，那就是"busybox 的 `2>&1` + exec"级别的问题 —— 报出该格。
 */

#include "probe.hpp"

using namespace v14v;

namespace {

void dump_fds(const char* tag) noexcept
{
    es("V14V INFO exec'd[");
    es(tag);
    es("] fd0..7 的 F_GETFD：");
    for (u64 k = 0; k < 8; ++k) {
        es(" ");
        en(static_cast<i64>(k));
        es(":");
        en(usr::sys3(usr::Nr_fcntl, k, 1 /*F_GETFD*/, 0));
    }
    es("\n");
    es("V14V INFO exec'd[");
    es(tag);
    es("] write(1) = ");
    en(usr::sys3(usr::Nr_write, 1, reinterpret_cast<u64>("WW"), 2));
    es("\n");
}

/* exec 之前的 fd 表：写 fd 0（控制台，任何形状下都不与管道冲突）。 */
void dump_fds_pre(const char* tag) noexcept
{
    es("V14V INFO exec前[");
    es(tag);
    es("] fd0..7 的 F_GETFD：");
    for (u64 k = 0; k < 8; ++k) {
        char b[16] = {};
        unsigned n = 0;
        i64 v = usr::sys3(usr::Nr_fcntl, k, 1 /*F_GETFD*/, 0);
        if (v < 0) { b[n++] = '-'; v = -v; }
        if (v == 0) { b[n++] = '0'; }
        char tmp[16] = {};
        unsigned t = 0;
        while (v > 0) { tmp[t++] = static_cast<char>('0' + (v % 10)); v /= 10; }
        while (t > 0) { b[n++] = tmp[--t]; }
        char head[8] = { ' ', '0', '+', 0 };
        head[1] = static_cast<char>('0' + (k < 10 ? k : 0));
        (void)usr::sys3(usr::Nr_write, 0, reinterpret_cast<u64>(head), 2);
        (void)usr::sys3(usr::Nr_write, 0, reinterpret_cast<u64>(":"), 1);
        (void)usr::sys3(usr::Nr_write, 0, reinterpret_cast<u64>(b), n);
    }
    (void)usr::sys3(usr::Nr_write, 0, reinterpret_cast<u64>("\n"), 1);
}

void shape(int variant, const u32* pfd) noexcept
{
    const u64 w = pfd[1];
    i64 r1 = 0;
    i64 r2 = 0;
    switch (variant) {
    case 1: r1 = usr::sys3(usr::Nr_dup3, w, 1, 0); break;                    // 基线
    case 2: r1 = usr::sys3(usr::Nr_dup3, w, 1, 0);
            r2 = usr::sys3(usr::Nr_dup3, 1, 2, 0); break;                    // 1 是管道，目标 = 控制台 2
    case 3: r1 = usr::sys3(usr::Nr_dup3, 1, 2, 0); break;                    // 1 是控制台
    case 4: r1 = usr::sys3(usr::Nr_dup3, w, 1, 0);
            r2 = usr::sys3(usr::Nr_dup3, 2, 1, 0); break;                    // 反向：源=控制台 2
    case 5: r1 = usr::sys3(usr::Nr_dup3, w, 1, 0);
            r2 = usr::sys3(usr::Nr_dup3, 1, 6, 0); break;                    // 目标 = 空闲的 6
    case 6: r1 = usr::sys3(usr::Nr_dup3, w, 6, 0);
            r2 = usr::sys3(usr::Nr_dup3, 6, 2, 0); break;                    // 源在 6（非 stdio）、目标 = 2
    case 7: r1 = usr::sys3(usr::Nr_dup3, w, 1, 0);
            r2 = usr::sys3(usr::Nr_dup3, 1, 2, 0);
            (void)usr::sys3(usr::Nr_dup3, 1, 2, 0); break;                    // 连做两次（看是否累积）
    default: break;
    }
    /* 把两次 dup3 的返回值也报出来（走 fd 0 = 控制台） */
    {
        char msg[16] = { 'r', '1', '=', 0 };
        unsigned n = 3;
        if (r1 < 0) { msg[n++] = '-'; r1 = -r1; }
        msg[n++] = static_cast<char>('0' + (r1 % 10));
        msg[n++] = ' ';
        msg[n++] = 'r';
        msg[n++] = '2';
        msg[n++] = '=';
        if (r2 < 0) { msg[n++] = '-'; r2 = -r2; }
        msg[n++] = static_cast<char>('0' + (r2 % 10));
        msg[n++] = '\n';
        (void)usr::sys3(usr::Nr_write, 0, reinterpret_cast<u64>(msg), n);
    }
}

} // namespace

/**
 * @brief 探针入口：跑完本文件的全部判据后以 0/1 退出。
 *
 * @param[in] argc 参数个数（多数探针只用它判"是不是被 exec 出来的第 2 个实例"）。
 * @param[in] argv 参数（同上；不解析成配置）。
 *
 * @post 判据全过则 `sys_exit(0)`，任一判据失败则退出码非 0，且每一格都在日志里各占一行。
 * @note 判据的构造理由与"失败长什么样"写在文件头的文档块里：探针的价值在于
 *       "缺陷存在时它必须变红"，所以每一格都要能单独指认。
 */
extern "C" void _start(long argc, char** argv) noexcept
{
    if (argc >= 2) {                       /* ---------- 被 exec 出来的那一份 ---------- */
        dump_fds((argc >= 2 && argv[1] != nullptr) ? argv[1] : "?");
        (void)usr::sys1(usr::Nr_exit, 0);
        for (;;) { }
    }

    begin("探针 T14-WRITER：dup3 之后 execve 的 fd 存活情况");   /* ---------- 引导那一份 ---------- */

    const char* tags[8] = { "", "E1 dup3(w,1)", "E2 +dup3(1,2)", "E3 只 dup3(1,2)", "E4 +dup3(2,1)",
                            "E5 +dup3(1,6)", "E6 dup3(w,6)+dup3(6,2)", "E7 dup3(1,2) x2" };
    for (int variant = 1; variant <= 7; ++variant) {
        u32 pfd[2] = { 0, 0 };
        if (usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(pfd), 0) != 0) { break; }
        const i64 kid = usr::sys0(usr::Nr_clone);
        if (kid == 0) {
            shape(variant, pfd);
            dump_fds_pre(tags[variant]);
            char p0[6] = { '/', 'i', 'n', 'i', 't', 0 };
            char a0[5] = { 'i', 'n', 'i', 't', 0 };
            char t[24] = {};
            unsigned n = 0;
            while (tags[variant][n] != 0 && n < 23) { t[n] = tags[variant][n]; ++n; }
            char* av[3] = { a0, t, 0 };
            (void)usr::sys4(usr::Nr_execve, reinterpret_cast<u64>(p0),
                            reinterpret_cast<u64>(av), 0, 0);
            es("V14V: child execve /init FAILED\n");
            (void)usr::sys1(usr::Nr_exit_group, 253);
            for (;;) { }
        }
        u64 st = 0;
        (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid), reinterpret_cast<u64>(&st), 0, 0);
        u8 buf[8] = {};
        const i64 n = usr::sys3(usr::Nr_read, static_cast<u64>(pfd[0]),
                                reinterpret_cast<u64>(buf), 7);
        es("V14V INFO ");
        es(tags[variant]);
        es("：父进程从管道读到 ");
        en(n);
        es(" 字节\n");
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
