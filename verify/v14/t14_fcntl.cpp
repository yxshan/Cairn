/**
 * @brief 复核探针：`fcntl` 的几个"标准"命令在本内核上是什么行为？
 * 起因：嵌套 shell 里的 `2>&1` 报 "sh: 1: Bad file descriptor"，
 * 而同一个 `2>&1` 在单层 shell 里正常。shell 做重定向时需要"保存 fd"，
 * busybox 用的是 `fcntl(fd, F_DUPFD_CLOEXEC, 10)`（= cmd 1030）。
 * 这条探针把几个 cmd 的返回值直接打出来，不猜。
 * ⚠️ 用户程序不能有 .bss。
 *
 * @resp    把 `fcntl` 几个标准命令的返回值直接打出来，看 `F_DUPFD_CLOEXEC`（cmd 1030）在本内核上的行为。
 * @nonresp 不猜原因；只给出每个 cmd 的原始返回值。
 * @onfail  与 POSIX 语义不符的命令要能一眼看出（返回码为负即写入日志）。
 */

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
