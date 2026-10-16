/**
 * @brief 独立探针：`dup3` 与 `fcntl(F_DUPFD)` 也必须共享同一个打开文件描述（共享偏移那一半）。
 *
 * 为什么单独写：b3 只对 `dup` 验了共享偏移；`dup3`/`F_DUPFD` 走的是另外两条代码路径
 * （`dup3` 还要先释放目标 fd）。被点名的缺陷原文是「`dup`/`dup3` 不共享文件偏移」，
 * 所以三条路径都要有自己的判据。
 *
 * ⚠️ 用户程序不能有 `.bss`（`user.ld` 的 ASSERT）。
 *
 * @resp    独立验 `dup3` 与 `fcntl(F_DUPFD)` 也共享同一个打开文件描述（`dup` 之外的两条代码路径）。
 * @nonresp 不重复 `dup` 已有的判据（那条已经被验过）。
 * @onfail  三条路径里任一条不共享偏移即判否 —— 缺陷原文点名的是"`dup`/`dup3` 不共享文件偏移"。
 */

#include "probe.hpp"

using namespace v14v;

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
    (void)argc; (void)argv;
    begin("探针 DUP3：dup3 / F_DUPFD 的打开文件描述共享（F3）");

    /* ---- dup3：把已打开的文件接到 7 号 fd 上，偏移必须共享 ---- */
    {
        const i64 fd = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                                 reinterpret_cast<u64>("/hello.txt"), 0, 0);
        char a[4] = {};
        const i64 r1 = usr::sys3(usr::Nr_read, static_cast<u64>(fd),
                                 reinterpret_cast<u64>(a), 3);          // 前进到 3
        const i64 d3 = usr::sys3(usr::Nr_dup3, static_cast<u64>(fd), 7, 0);
        char b[4] = {};
        const i64 r2 = usr::sys3(usr::Nr_read, 7, reinterpret_cast<u64>(b), 1);
        mark("dup3 到 7 号 fd 成功", d3 == 7, d3);
        mark("dup3 共享偏移（7 号 fd 从偏移 3 读到 'l'）",
             r1 == 3 && r2 == 1 && b[0] == 'l', r2);
        /* 反向：在 7 号上 lseek(SEEK_END) 则 原 fd 的 SEEK_CUR 也到 25 */
        (void)usr::sys3(usr::Nr_lseek, 7, 0, 2);
        const i64 pos = usr::sys3(usr::Nr_lseek, static_cast<u64>(fd), 0, 1);
        mark("dup3 共享偏移（一边 lseek(END)，另一边 SEEK_CUR = 25）", pos == 25, pos);
        (void)usr::sys1(usr::Nr_close, static_cast<u64>(fd));
        (void)usr::sys1(usr::Nr_close, 7);
    }

    /* ---- fcntl(F_DUPFD, 12)：同样共享 ---- */
    {
        const i64 fd = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                                 reinterpret_cast<u64>("/hello.txt"), 0, 0);
        char a[2] = {};
        (void)usr::sys3(usr::Nr_read, static_cast<u64>(fd), reinterpret_cast<u64>(a), 1);
        const i64 dd = usr::sys3(usr::Nr_fcntl, static_cast<u64>(fd), 0 /*F_DUPFD*/, 12);
        char b[2] = {};
        const i64 r2 = usr::sys3(usr::Nr_read, static_cast<u64>(dd), reinterpret_cast<u64>(b), 1);
        mark("F_DUPFD 到 >=12 号 fd", dd >= 12, dd);
        mark("F_DUPFD 共享偏移（从偏移 1 读到 'e'）", r2 == 1 && b[0] == 'e', r2);
        (void)usr::sys1(usr::Nr_close, static_cast<u64>(fd));
        if (dd >= 3) { (void)usr::sys1(usr::Nr_close, static_cast<u64>(dd)); }
    }

    /* ---- 反例参照：独立的 两次 open 必须各自有偏移（否则就是把 ofd 做成全局了） ---- */
    {
        const i64 f1 = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                                 reinterpret_cast<u64>("/hello.txt"), 0, 0);
        const i64 f2 = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                                 reinterpret_cast<u64>("/hello.txt"), 0, 0);
        char a[4] = {};
        (void)usr::sys3(usr::Nr_read, static_cast<u64>(f1), reinterpret_cast<u64>(a), 4);
        char b[4] = {};
        const i64 r2 = usr::sys3(usr::Nr_read, static_cast<u64>(f2), reinterpret_cast<u64>(b), 1);
        mark("两次独立 open 各自从 0 开始（不是全局共享偏移）",
             f1 != f2 && f2 >= 3 && r2 == 1 && b[0] == 'h', r2);
        (void)usr::sys1(usr::Nr_close, static_cast<u64>(f1));
        (void)usr::sys1(usr::Nr_close, static_cast<u64>(f2));
    }

    const int rc = finish();
    (void)usr::sys1(usr::Nr_exit, static_cast<u64>(rc));
    for (;;) { }
}
