/**
 * @brief 临时诊断探针：脚本在 B 段之后停住，逐条定位是哪一条命令让 busybox 的 sh 退出。
 * 用 `exec 2>&1` 把整个子 shell 的 stderr 并进管道，这样错误信息也看得到。
 * @see docs/v1/子代理-v14-B3-任务单.md
 *
 * @resp    逐条定位"哪一条命令让 busybox 的 sh 退出"（B 段之后脚本停住的那次）。
 * @nonresp 不做验收判据；它是一次性的诊断装置。
 * @onfail  用 `exec 2>&1` 把整个子 shell 的 stderr 并进管道，于是出错的那条命令自己会说话。
 */

#include "probe.hpp"

using namespace v14v;

namespace {

[[nodiscard]] u64 capture_sh(const char* script, char* buf, u64 cap, i64* out_status) noexcept
{
    u32 pfd[2] = { 0, 0 };
    *out_status = -1;
    if (usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(pfd), 0) != 0) { return 0; }
    const i64 kid = usr::sys0(usr::Nr_clone);
    if (kid < 0) { return 0; }
    if (kid == 0) {
        (void)usr::sys1(usr::Nr_close, static_cast<u64>(pfd[0]));
        (void)usr::sys3(usr::Nr_dup3, static_cast<u64>(pfd[1]), 1, 0);
        (void)usr::sys3(usr::Nr_dup3, static_cast<u64>(pfd[1]), 2, 0);
        (void)usr::sys1(usr::Nr_close, static_cast<u64>(pfd[1]));
        static char b0[] = "busybox";
        static char b1[] = "sh";
        static char b2[] = "-c";
        static char sc[1024] = { ' ' };
        unsigned k = 0;
        while (script[k] != 0 && k < sizeof(sc) - 1) { sc[k] = script[k]; ++k; }
        sc[k] = 0;
        static char* av[5] = { b0, b1, b2, sc, nullptr };
        (void)usr::sys4(usr::Nr_execve, reinterpret_cast<u64>("/bin/busybox"),
                        reinterpret_cast<u64>(av), 0, 0);
        (void)usr::sys1(usr::Nr_exit_group, 253);
        for (;;) { }
    }
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(pfd[1]));
    u64 n = 0;
    for (;;) {
        if (n + 1 < cap) {
            const i64 r = usr::sys3(usr::Nr_read, static_cast<u64>(pfd[0]),
                                    reinterpret_cast<u64>(buf + n), cap - 1 - n);
            if (r > 0) { n += static_cast<u64>(r); continue; }
        }
        u64 ws = 0;
        const i64 w = usr::sys4(usr::Nr_wait4, static_cast<u64>(kid),
                                reinterpret_cast<u64>(&ws), 1, 0);
        if (w == kid) { *out_status = static_cast<i64>(ws); break; }
        (void)usr::sys0(usr::Nr_sched_yield);
    }
    for (int k = 0; k < 64 && n + 1 < cap; ++k) {
        const i64 r = usr::sys3(usr::Nr_read, static_cast<u64>(pfd[0]),
                                reinterpret_cast<u64>(buf + n), cap - 1 - n);
        if (r <= 0) { break; }
        n += static_cast<u64>(r);
    }
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(pfd[0]));
    buf[n] = 0;
    return n;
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
    (void)argc;
    (void)argv;
    begin("探针 T16-DBG：定位脚本在第 B 段之后停住的原因");

    /* 先由探针自己建好 /f1，脚本只做"截断既有文件"这一件事 */
    const i64 fd = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                             reinterpret_cast<u64>("/f1"), 0x40 | 1, 0o644);
    static char hb[8] = { 'h', 'i', 0, 0, 0, 0, 0, 0 };
    if (fd >= 3) { (void)usr::sys3(usr::Nr_write, static_cast<u64>(fd), reinterpret_cast<u64>(hb), 2); }
    es("V14V INFO 预建 /f1 fd="); en(fd); es("\n");

    static char cap[2048] = { ' ' };
    i64 st = 0;
    const u64 n = capture_sh(
        "exec 2>&1; "
        "echo C0; "
        "echo zz > /f1; echo c1=$?; "
        "busybox cat /f1; echo c2=$?; "
        "touch /f1; echo c3=$?; "
        "echo D1; busybox cat /f1; echo d2=$?; "
        "echo a > /f3; echo b >> /f3; echo f1=$?; "
        "echo F1; busybox cat /f3; echo f2=$?; "
        "echo piped | busybox cat > /f4; echo g1=$?; "
        "echo G1; busybox cat /f4; echo g2=$?; "
        "busybox cat /hello.txt; echo r1=$?; "
        "echo TEND",
        cap, sizeof(cap), &st);
    es("V14V INFO 捕获 = \""); es(cap); es("\"\n");
    es("V14V INFO 状态 = "); en(st); es(" 字节 = "); en(static_cast<i64>(n)); es("\n");

    const int rc = finish();
    (void)usr::sys1(usr::Nr_exit, static_cast<u64>(rc));
    for (;;) { }
}
