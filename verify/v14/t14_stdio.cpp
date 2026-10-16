/* ★ t14（verifier）独立探针：G2 —— fd 0/1/2 是不是**真表项**，以及那条"回落"是不是真没了。
 *
 * 全部判据都是**行为**的，不引用 t13 的日志/叙述。契约点名的五格 + 我自己加的几格：
 *   ① read(0) == 0（EOF；Linux 语义。旧行为是 -EBADF）
 *   ② fcntl(1, F_GETFD) == 0（fd 1 存在且无 CLOEXEC）
 *   ③ dup3(2, 1) == 1（shell 的 `2>&1` / `1>&2` 的基础）
 *   ④ dup3(1, 2) == 2
 *   ⑤ close(1) 之后 write(1) == -EBADF（**不是**悄悄写串口 —— 那条回落必须真的删掉）
 *   ⑥ 控制台 fd 被 `dup` 之后（fd ≥ 3）仍然能写（没有能力对象也要能工作）
 *   ⑦ fstat(1) / ioctl(1, TCGETS) 对控制台仍然可用
 *   ⑧ 从来没用过的 fd（31）写 ⇒ -EBADF
 * ⚠️ 用户程序不能有 .bss。报告一律走 fd 2（它一直是控制台）。 */

#include "probe.hpp"

using namespace v14v;

namespace {

[[nodiscard]] i64 write1(const char* s, u64 n) noexcept
{
    return usr::sys3(usr::Nr_write, 1, reinterpret_cast<u64>(s), n);
}

} // namespace

extern "C" void _start(long argc, char** argv) noexcept
{
    (void)argc;
    (void)argv;
    begin("探针 T14-STDIO：fd 0/1/2 真表项（G2）");

    /* ① read(0)：控制台输入 = 没有输入源 ⇒ EOF(0) */
    char b[8] = {};
    const i64 r0 = usr::sys3(usr::Nr_read, 0, reinterpret_cast<u64>(b), 4);
    mark("read(0) == 0（EOF；不是 -EBADF）", r0 == 0, r0);

    /* ② fcntl(1, F_GETFD) */
    const i64 g1 = usr::sys3(usr::Nr_fcntl, 1, 1, 0);
    mark("fcntl(1, F_GETFD) == 0（fd 1 是真表项）", g1 == 0, g1);

    /* ⑥ 先把 fd 1 复制到 fd ≥3：控制台没有能力对象，这条也要工作 */
    const i64 d1 = usr::sys1(usr::Nr_dup, 1);
    mark("dup(1) 给出 fd >= 3", d1 >= 3, d1);
    if (d1 >= 3) {
        const i64 w = usr::sys3(usr::Nr_write, static_cast<u64>(d1),
                                reinterpret_cast<u64>("V14V: dup'd console ok\n"), 23);
        mark("复制出来的控制台 fd 仍然能写（23 字节）", w == 23, w);
        (void)usr::sys1(usr::Nr_close, static_cast<u64>(d1));
    }

    /* ⑦ 控制台的 fstat / ioctl */
    u8 st[128] = {};
    const i64 fs = usr::sys2(usr::Nr_fstat, 1, reinterpret_cast<u64>(st));
    info("fstat(1) 的返回（0 且 st_mode 是字符设备）", fs);
    u8 term[64] = {};
    const i64 io = usr::sys3(usr::Nr_ioctl, 1, 0x5401 /*TCGETS*/, reinterpret_cast<u64>(term));
    mark("ioctl(1, TCGETS) == 0（控制台仍按字符设备处理）", io == 0, io);

    /* ③ dup3(2, 1)：让 fd 1 指向 fd 2 控制台 */
    const i64 d21 = usr::sys3(usr::Nr_dup3, 2, 1, 0);
    mark("dup3(2, 1) == 1（`2>&1` 的第一步）", d21 == 1, d21);

    /* ④ dup3(1, 2) */
    const i64 d12 = usr::sys3(usr::Nr_dup3, 1, 2, 0);
    mark("dup3(1, 2) == 2", d12 == 2, d12);

    /* ⑧ 没用过的 fd */
    const i64 w31 = usr::sys3(usr::Nr_write, 31, reinterpret_cast<u64>("x"), 1);
    mark("write(31)（从未分配）= -EBADF", w31 == -9, w31);

    /* ⑤ 关键：close(1) 之后 write(1) 必须 -EBADF（回落真的删掉了） */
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

    /* 给引导的 V10 门禁一个 fork（`verify_processes` 要求 init 至少 fork 一次） */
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
