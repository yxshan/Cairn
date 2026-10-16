/**
 * @brief 对抗性探针：`fd 0/1/2` 到底是不是"真表项"。
 *
 * 为什么问这个：此前那份叙述写着「引导进程现在有 fd 0（控制台输入，
 * `read(0)`=EOF 而不是 `-EBADF`）」，并把复核阶段那条观测（`rm -r` 在提示上读到 EOF
 * 后静默回 0）归因于此。但把全仓 `.kind` 的写入点穷举一遍，只有 1（文件）/2（通道）/3（目录）
 * —— 没有任何地方创建 `kind == 4`（控制台）的表项。本探针用行为把这件事判定出来，
 * 不靠读代码结论。
 *
 * 三条判据：
 *   1.  `read(0, buf, 4)`：Linux 语义 = 0（EOF）；`-9` = 这个 fd 没打开（旧行为）；
 *   2.  `dup3(1, 2, 0)`：这就是 shell 的 `2>&1`。Linux 上 fd 1 永远存在 则 应当成功；
 *      `fd 1` 不是表项时这条回 `-EBADF`（busybox `sh` 报 "Bad file descriptor" 的来源）；
 *   3.  `write(2, …)`：fd 2 的控制台回落必须仍然可用（否则整个日志体系都塌了）。
 * ⚠️ 用户程序不能有 .bss。
 *
 * @resp    判定 `fd 0/1/2` 到底是不是真表项：`read(0)`、`dup3(1,2)`、`write(2)` 三条行为判据。
 * @nonresp 不解释"为什么会这样"，也不改内核；只把三种 fd 的实际返回码打出来。
 * @onfail  任一条与 Linux 语义不符就把该条判否，并写明期望值（0 / 成功 / 仍可写）。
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
    (void)argc;
    (void)argv;
    begin("探针 T12-FD0：fd 0/1/2 是不是「真表项」（F6 的根因是否真的被修）");

    char buf[8] = {};
    // 判据 1：fd 0。判别点是"回 -9（EBADF）还是别的值"，而不是"回 0 还是别的值" ——
    // 因为这里要区分的正是"fd 0 是一个真表项、只是控制台无输入"与"fd 0 根本没打开"。
    const i64 r0 = usr::sys3(usr::Nr_read, 0, reinterpret_cast<u64>(buf), 4);
    info("read(0, buf, 4)（0 = EOF / -9 = -EBADF）", r0);
    mark("read(0) 不是 -EBADF（t10/t11 的 F6 叙述说「fd 0 已建立」）", r0 != -9, r0);

    // 判据 2：`dup3(1, 2, 0)` 就是 shell 的 `2>&1`（把 stdout 复制到 stderr 上）。
    // 期望成功且返回新 fd 号 2；回 -EBADF 就说明 fd 1 不是一个真表项，
    // 那正是 busybox 的 sh 报 "Bad file descriptor" 的来源。
    const i64 d = usr::sys3(usr::Nr_dup3, 1, 2, 0);
    info("dup3(1, 2, 0) —— 就是 shell 的 `2>&1`", d);
    mark("dup3(fd1 → fd2) 成功（即 `2>&1` 可用；Linux 上 fd 1 永远存在）", d == 2, d);

    // 判据 3：fd 2 仍然可写。这一条是反向的哨兵：如果为了让 fd 0/1/2 变成真表项
    // 而顺手把控制台的回落删掉，整个日志体系（所有探针的输出）都会一起塌 —— 所以必须一起判。
    const i64 w = usr::sys3(usr::Nr_write, 2,
                            reinterpret_cast<u64>("V14V: fd2 write ok\n"), 19);
    mark("write(2) 仍然可用（控制台回落没被破坏）", w == 19, w);

    const i64 fc = usr::sys3(usr::Nr_fcntl, 1, 1 /*F_GETFD*/, 0);
    info("fcntl(1, F_GETFD)（-9 = fd 1 不是表项）", fc);

    // 给引导的父进程门禁一个 fork：`verify_processes` 要求 init 至少 fork 一次，
    // 少了它 `make test` 的 `fork inherited` 判据会失败（与本探针的判据无关，但不能省）。
    {
        const i64 kid = usr::sys0(usr::Nr_clone);
        // 子进程立刻退出：它只是为了让父进程有一次"收尸"的机会。
        if (kid == 0) { (void)usr::sys1(usr::Nr_exit, 0); for (;;) { } }
        u64 st = 0;
        (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid), reinterpret_cast<u64>(&st), 0, 0);
    }

    const int rc = finish();
    (void)usr::sys1(usr::Nr_exit, static_cast<u64>(rc));
    for (;;) { }
}
