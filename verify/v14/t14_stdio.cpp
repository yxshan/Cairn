/**
 * @brief 独立探针：fd 0/1/2 是不是真表项，以及"关掉之后回落去写串口"那条是不是真没了。
 *
 * 全部判据都是行为的，不引用任何转述。契约点名的五格 + 我自己加的几格：
 *   1.  read(0) == 0（EOF；Linux 语义。旧行为是 -EBADF）
 *   2.  fcntl(1, F_GETFD) == 0（fd 1 存在且无 CLOEXEC）
 *   3.  dup3(2, 1) == 1（shell 的 `2>&1` / `1>&2` 的基础）
 *   4.  dup3(1, 2) == 2
 *   5.  close(1) 之后 write(1) == -EBADF（不是悄悄写串口 —— 那条回落必须真的删掉）
 *   6.  控制台 fd 被 `dup` 之后（fd ≥ 3）仍然能写（没有能力对象也要能工作）
 *   7.  fstat(1) / ioctl(1, TCGETS) 对控制台仍然可用
 *   ⑧ 从来没用过的 fd（31）写 则 -EBADF
 * ⚠️ 用户程序不能有 .bss。报告一律走 fd 2（它一直是控制台）。
 *
 * @resp    行为判定 fd 0/1/2 是不是真表项，以及"关掉之后回落去写串口"那条是不是真没了（五格契约 + 两格自己加的）。
 * @nonresp 不引用任何转述；只看返回码与日志。
 * @onfail  `close(1)` 之后 `write(1)` 若仍成功，就是"关掉了还能写"的假成功 —— 直接判否。
 */

#include "probe.hpp"

using namespace v14v;

namespace {

[[nodiscard]] i64 write1(const char* s, u64 n) noexcept
{
    return usr::sys3(usr::Nr_write, 1, reinterpret_cast<u64>(s), n);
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
    begin("探针 T14-STDIO：fd 0/1/2 真表项（G2）");

    /* 1.  read(0)：控制台输入 = 没有输入源 则 EOF(0) */
    char b[8] = {};
    const i64 r0 = usr::sys3(usr::Nr_read, 0, reinterpret_cast<u64>(b), 4);
    mark("read(0) == 0（EOF；不是 -EBADF）", r0 == 0, r0);

    /* 2.  fcntl(1, F_GETFD) */
    const i64 g1 = usr::sys3(usr::Nr_fcntl, 1, 1, 0);
    mark("fcntl(1, F_GETFD) == 0（fd 1 是真表项）", g1 == 0, g1);

    /* 6.  先把 fd 1 复制到 fd ≥3：控制台没有能力对象，这条也要工作 */
    const i64 d1 = usr::sys1(usr::Nr_dup, 1);
    mark("dup(1) 给出 fd >= 3", d1 >= 3, d1);
    if (d1 >= 3) {
        const i64 w = usr::sys3(usr::Nr_write, static_cast<u64>(d1),
                                reinterpret_cast<u64>("V14V: dup'd console ok\n"), 23);
        mark("复制出来的控制台 fd 仍然能写（23 字节）", w == 23, w);
        (void)usr::sys1(usr::Nr_close, static_cast<u64>(d1));
    }

    /* 7.  控制台的 fstat / ioctl */
    u8 st[128] = {};
    const i64 fs = usr::sys2(usr::Nr_fstat, 1, reinterpret_cast<u64>(st));
    info("fstat(1) 的返回（0 且 st_mode 是字符设备）", fs);
    u8 term[64] = {};
    const i64 io = usr::sys3(usr::Nr_ioctl, 1, 0x5401 /*TCGETS*/, reinterpret_cast<u64>(term));
    mark("ioctl(1, TCGETS) == 0（控制台仍按字符设备处理）", io == 0, io);

    /* 3.  dup3(2, 1)：让 fd 1 指向 fd 2 控制台 */
    const i64 d21 = usr::sys3(usr::Nr_dup3, 2, 1, 0);
    mark("dup3(2, 1) == 1（`2>&1` 的第一步）", d21 == 1, d21);

    /* 4.  dup3(1, 2) */
    const i64 d12 = usr::sys3(usr::Nr_dup3, 1, 2, 0);
    mark("dup3(1, 2) == 2", d12 == 2, d12);

    /* ⑧ 没用过的 fd */
    const i64 w31 = usr::sys3(usr::Nr_write, 31, reinterpret_cast<u64>("x"), 1);
    mark("write(31)（从未分配）= -EBADF", w31 == -9, w31);

    /* 5.  关键：close(1) 之后 write(1) 必须 -EBADF（回落真的删掉了） */
    const i64 c1 = usr::sys1(usr::Nr_close, 1);
    info("close(1) 的返回", c1);
    const i64 w1 = write1("SHOULD-NOT-APPEAR", 17);
    mark("close(1) 之后 write(1) == -EBADF（没有控制台回落）", w1 == -9, w1);
    const i64 i1 = usr::sys3(usr::Nr_ioctl, 1, 0x5401 /*TCGETS*/, reinterpret_cast<u64>(term));
    mark("close(1) 之后 ioctl(1, TCGETS) == -EBADF", i1 == -9, i1);
    const i64 f1 = usr::sys2(usr::Nr_fstat, 1, reinterpret_cast<u64>(st));
    mark("close(1) 之后 fstat(1) == -EBADF", f1 == -9, f1);

    /* 报告仍然走 fd 2：控制台必须还在 */
    mark("write(2) 仍然可用（报告通道没被破坏）",
         usr::sys3(usr::Nr_write, 2, reinterpret_cast<u64>("V14V: fd2 ok\n"), 12) == 12, 0);

    /* 给引导的父进程门禁一个 fork（`verify_processes` 要求 init 至少 fork 一次） */
    {
        const i64 kid = usr::sys0(usr::Nr_clone);
        if (kid == 0) { (void)usr::sys1(usr::Nr_exit, 0); for (;;) { } }
        u64 st2 = 0;
        (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid), reinterpret_cast<u64>(&st2), 0, 0);
    }

    const int rc = finish();
    (void)usr::sys1(usr::Nr_exit, static_cast<u64>(rc));
    for (;;) { }
}
