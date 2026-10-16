/**
 * @brief 复核探针：量出"刚引导起来的用户进程还剩下多少能力/打开文件描述预算"，
 * 以及 fork 一次之后预算掉了多少（t14_cap3 显示第二轮起 dup3 就 -EMFILE）。
 * 手法：`dup(管道写端)` 不关（每次吃一个 fd 槽 + 一个能力槽），数到失败为止。
 *   F  刚起来：能 dup 几次（= 两个预算里较小的那个）
 *   第 2 组：上一组全关掉之后 fork 一次（子进程立刻退出），再数：掉了多少
 *   第 3 组：再 fork 一次，再数
 * ⚠️ 用户程序不能有 .bss。
 *
 * @resp    量"刚引导起来的用户进程还剩多少 fd/能力预算"，以及每次 fork 之后掉多少（`dup` 到失败为止）。
 * @nonresp 不释放也不修复；三组数字就是全部产出。
 * @onfail  前后两组的差值即"每次 fork 的固定开销"；差值异常（如一次掉一整个预算）就报出。
 */

#include "probe.hpp"

using namespace v14v;

namespace {

void show(const char* tag, int n, i64 e) noexcept
{
    es("V14V INFO ");
    es(tag);
    es("：成功 ");
    en(static_cast<i64>(n));
    es(" 次；失败码 = ");
    en(e);
    es("\n");
}

/* dup 到失败；返回成功次数，失败码写入 *err。已成功的不关（故意吃掉预算）。 */
[[nodiscard]] int dup_until_fail(i64 src, i64* err, int* first_fd, int* last_fd) noexcept
{
    int n = 0;
    *err = 0;
    *first_fd = -1;
    *last_fd = -1;
    for (int i = 0; i < 80; ++i) {
        const i64 d = usr::sys1(usr::Nr_dup, static_cast<u64>(src));
        if (d < 3) { *err = d; break; }
        if (*first_fd < 0) { *first_fd = static_cast<int>(d); }
        *last_fd = static_cast<int>(d);
        ++n;
    }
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
    begin("探针 T14-CAP4：用户进程还剩多少能力/描述符预算");

    u32 pfd[2] = { 0, 0 };
    if (usr::sys2(usr::Nr_pipe2, reinterpret_cast<u64>(pfd), 0) != 0) {
        const int r = finish(); (void)usr::sys1(usr::Nr_exit, static_cast<u64>(r)); for (;;) { }
    }

    i64 e1 = 0;
    int f1 = -1;
    int l1 = -1;
    const int n1 = dup_until_fail(static_cast<i64>(pfd[1]), &e1, &f1, &l1);
    show("F  刚起来：dup 到失败", n1, e1);
    es("V14V INFO F  拿到的 fd 范围 ");
    en(f1);
    es(" .. ");
    en(l1);
    es("\n");

    /* 全部关掉，回到干净状态 */
    for (int fd = f1; fd >= 0 && fd <= l1; ++fd) { (void)usr::sys1(usr::Nr_close, static_cast<u64>(fd)); }

    for (int round = 2; round <= 3; ++round) {
        /* fork 一次（子进程立刻退出）*/
        {
            const i64 kid = usr::sys0(usr::Nr_clone);
            if (kid == 0) { (void)usr::sys1(usr::Nr_exit, 0); for (;;) { } }
            u64 st = 0;
            (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid), reinterpret_cast<u64>(&st), 0, 0);
        }
        i64 e = 0;
        int ff = -1;
        int ll = -1;
        const int n = dup_until_fail(static_cast<i64>(pfd[1]), &e, &ff, &ll);
        show(round == 2 ? "F2 fork 1 次之后：dup 到失败" : "F3 fork 2 次之后：dup 到失败", n, e);
        for (int fd = ff; fd >= 0 && fd <= ll; ++fd) { (void)usr::sys1(usr::Nr_close, static_cast<u64>(fd)); }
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
