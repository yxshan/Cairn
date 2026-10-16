/* ★ t14（verifier）：`fcntl` 的几个"标准"命令在本内核上是什么行为？
 * 起因：t14_redirect2 里**嵌套 shell 的 `2>&1` 报 "sh: 1: Bad file descriptor"**，
 * 而同一个 `2>&1` 在单层 shell 里正常。shell 做重定向时需要"保存 fd"，
 * busybox 用的是 `fcntl(fd, F_DUPFD_CLOEXEC, 10)`（= cmd 1030）。
 * 这条探针把几个 cmd 的返回值直接打出来，不猜。
 * ⚠️ 用户程序不能有 .bss。 */

#include "probe.hpp"

using namespace v14v;

namespace {

void one(const char* name, u64 cmd, u64 arg) noexcept
{
    es("V14V INFO fcntl(1, ");
    es(name);
    es(") = ");
    en(usr::sys3(usr::Nr_fcntl, 1, cmd, arg));
    es("\n");
}

} // namespace

extern "C" void _start(long argc, char** argv) noexcept
{
    (void)argc;
    (void)argv;
    begin("探针 T14-FCNTL：fd 保存类命令的实测");

    one("F_DUPFD(0), arg=10", 0, 10);
    one("F_DUPFD_CLOEXEC(1030), arg=10", 1030, 10);
    one("F_GETFD(1)", 1, 0);
    one("F_GETFL(3)", 3, 0);
    one("F_SETFD(2), arg=1（置 CLOEXEC）", 2, 1);
    one("F_GETFD(1) 再看一次", 1, 0);
    one("F_SETFD(2), arg=0（清掉）", 2, 0);
    one("F_GETFD(1) 第三次", 1, 0);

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
