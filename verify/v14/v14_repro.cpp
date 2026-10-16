/**
 * @brief 独立探针 G：追查"busybox 重定向打死内核"是否可确定复现。
 *
 * 事实（两份原始日志都在 docs/v1 下那一轮的 raw 目录 —— 复核第一轮的原始输出）：
 *   · 探针 A 的第 1 次运行里，`busybox sh -c 'echo hi > /v14v-out || exit 5'`
 *     触发 `EXCEPTION scause=0xf stval=0x0 sepc=0xac1d8 spp=0` + PANIC，
 *     而 `0xac1d8` 是 busybox 里的 `sb zero,0(zero)`（musl 风格的 `a_crash()`，
 *     二进制里共 12 处）。
 *   · 探针 F（单独跑同一条命令）没有 panic：sh 正常以 5 退出。
 *   则 差别在"命令之前的系统调用序列"。本探针把探针 A 里那段前置序列重现出来再跑同一条命令：
 *      1.  open/close 一个文件；2.  dup 链；3.  pipe + `dup3(pipe_w, 1)` + close(1)；
 *      4.  对已存在文件 `O_WRONLY`/`O_TRUNC` open；5.  对不存在文件 `O_CREAT`。
 *
 * 输出：能走到 `V14V DONE` 则 本次没复现（说明它是间歇的，不是这条序列注定触发）；
 *       看到 PANIC 则 复现成功（把这条序列交给实现者即可定位）。

 *
 * @resp    追查"busybox 重定向打死内核"是否可确定复现：两份原始日志给出的事实能否再次出现。
 * @nonresp 不引入新的变量，只重复已知条件。
 * @onfail  能复现则给出确定条件，不能复现则如实记录"不确定"——不猜。
 */

#include "probe.hpp"

using namespace v14v;

namespace {

[[nodiscard]] i64 open_hello() noexcept
{
    return usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                     reinterpret_cast<u64>("/hello.txt"), 0, 0);
}

/* 与探针 A 相同的那段"fd 折腾" */
void fd_churn() noexcept
{
    const i64 fd = open_hello();
    es("V14V INFO churn: open fd="); en(fd); es("\n");
    if (fd < 3) { return; }
    const i64 d1 = usr::sys1(usr::Nr_dup, static_cast<u64>(fd));
    const i64 d2 = usr::sys3(usr::Nr_fcntl, static_cast<u64>(fd), 0, 10);
    es("V14V INFO churn: dup="); en(d1); es(" F_DUPFD(10)="); en(d2); es("\n");

    u32 pfd[2] = { 0, 0 };
    const i64 p = usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(pfd), 0);
    es("V14V INFO churn: pipe2="); en(p); es(" pfd=["); en(pfd[0]); es(","); en(pfd[1]); es("]\n");
    const i64 d3 = usr::sys3(usr::Nr_dup3, static_cast<u64>(pfd[1]), 1, 0);
    es("V14V INFO churn: dup3(pipe_w,1)="); en(d3); es("\n");
    (void)usr::sys1(usr::Nr_close, 1);
    const i64 e = usr::sys3(usr::Nr_dup3, static_cast<u64>(pfd[0]), 5, 0x8'0000ull);
    es("V14V INFO churn: dup3(read,5,CLOEXEC)="); en(e); es("\n");

    (void)usr::sys1(usr::Nr_close, static_cast<u64>(d1));
    if (d2 >= 3) { (void)usr::sys1(usr::Nr_close, static_cast<u64>(d2)); }
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(pfd[0]));
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(pfd[1]));
    if (e >= 3) { (void)usr::sys1(usr::Nr_close, static_cast<u64>(e)); }

    const i64 w = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                            reinterpret_cast<u64>("/hello.txt"), 1, 0);
    es("V14V INFO churn: openat(O_WRONLY)="); en(w); es("\n");
    if (w >= 3) {
        const i64 wr = usr::sys3(usr::Nr_write, static_cast<u64>(w),
                                 reinterpret_cast<u64>("x"), 1);
        es("V14V INFO churn: write(那个 fd)="); en(wr); es("\n");
        (void)usr::sys1(usr::Nr_close, static_cast<u64>(w));
    }
    const i64 t = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                            reinterpret_cast<u64>("/hello.txt"), 0x201, 0);
    es("V14V INFO churn: openat(O_WRONLY|O_TRUNC)="); en(t); es("\n");
    if (t >= 3) { (void)usr::sys1(usr::Nr_close, static_cast<u64>(t)); }
    const i64 c = usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                            reinterpret_cast<u64>("/v14v-new"), 0101, 0o644);
    es("V14V INFO churn: openat(O_CREAT)="); en(c); es("\n");
    if (c >= 3) { (void)usr::sys1(usr::Nr_close, static_cast<u64>(c)); }
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(fd));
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
    begin("探针 G：fd 折腾 + busybox 重定向（追复现）");

    fd_churn();
    es("V14V INFO 即将执行：busybox sh -c 'echo hi > /v14v-out || exit 5'\n");
    const i64 rd = run_sh("echo hi > /v14v-out || exit 5");
    mark("busybox sh 的 \"> 不存在的文件\" 不打死内核（应回 5）", rd == 5, rd);

    const int rc = finish();
    (void)usr::sys1(usr::Nr_exit, static_cast<u64>(rc));
    for (;;) { }
}
