/* ★ t12 的对抗性探针：F3 的**降级路径是否可达**。
 *
 * 背景（读源码得到，见 src/syscall/syscall.cpp 的 `case Nr_dup3`）：
 *   `dup3(oldfd, newfd, …)` 覆盖一个**已占用**的 newfd 时，释放了它的能力（旧 cap）、
 *   也处理了管道的引用计数，但**没有回收它占的打开文件描述（ofd）**。
 *   `openat` 每次成功都分配一个 ofd（`Max_ofds = 32`），而 `ofd_alloc` 失败时
 *   `openat` **静默**退回"私有偏移"（`ofd == 0`）—— 那样 `dup` 就**不再共享**
 *   文件偏移（POSIX 违反），而且没有任何日志。
 *
 * 本探针把"泄漏"变成可判别的观测：
 *   ① 先证明共享确实成立（基线）；
 *   ② 做 40 次 `open` + `dup3(→8)`（每次都覆盖 fd 8 ⇒ 若真有泄漏，每次泄漏一个 ofd）；
 *   ③ 再测共享：若降级路径可达，第 33 次之后的 open 会拿到 `ofd == 0` ⇒ **不再共享**。
 *
 * 判据的判别方式（不依赖任何内核内部量）：
 *   在两个共享同一 ofd 的 fd 上，A 读 3 字节后 B 读 3 字节必须从偏移 3 起（首字节 'l'）；
 *   若不共享（B 自己的私有偏移还是 0），首字节是 'h'。
 * ⚠️ 用户程序不能有 .bss。 */

#include "probe.hpp"

using namespace v14v;

namespace {

[[nodiscard]] i64 open_hello() noexcept
{
    return usr::sys4(usr::Nr_openat, static_cast<u64>(-100),
                     reinterpret_cast<u64>("/hello.txt"), 0, 0);
}

/* 返回：true = 两个 fd 共享偏移（POSIX）；false = 各走各的私有偏移（降级）。
 * 附带把观测到的第二个字节打印出来当原始证据。 */
[[nodiscard]] bool shared_offset(const char* why, i64* out_fd_a, i64* out_fd_b) noexcept
{
    const i64 a = open_hello();
    if (a < 3) { es("V14V INFO openat 失败 = "); en(a); es("\n"); return false; }
    const i64 b = usr::sys1(usr::Nr_dup, static_cast<u64>(a));
    if (b < 3) { es("V14V INFO dup 失败 = "); en(b); es("\n"); return false; }
    char x[4] = {};
    char y[4] = {};
    (void)usr::sys3(usr::Nr_read, static_cast<u64>(a), reinterpret_cast<u64>(x), 3);
    (void)usr::sys3(usr::Nr_read, static_cast<u64>(b), reinterpret_cast<u64>(y), 3);
    es("V14V INFO "); es(why);
    es(": A 读到 \""); (void)usr::sys3(usr::Nr_write, 2, reinterpret_cast<u64>(x), 3);
    es("\"，B 读到 \""); (void)usr::sys3(usr::Nr_write, 2, reinterpret_cast<u64>(y), 3);
    es("\"（B 首字节 'l' = 共享，'h' = 私有偏移）\n");
    *out_fd_a = a;
    *out_fd_b = b;
    return y[0] == 'l';
}

} // namespace

extern "C" void _start(long argc, char** argv) noexcept
{
    (void)argc;
    (void)argv;
    begin("探针 T12-OFD：F3 的降级路径（ofd 表满）是否可达");

    /* ① 基线 */
    i64 a = 0;
    i64 b = 0;
    const bool base = shared_offset("基线", &a, &b);
    mark("基线：dup 出来的 fd 共享偏移（F3 的正面判据）", base, base ? 1 : 0);
    if (a >= 3) { (void)usr::sys1(usr::Nr_close, static_cast<u64>(a)); }
    if (b >= 3) { (void)usr::sys1(usr::Nr_close, static_cast<u64>(b)); }

    /* ② 40 次 open + dup3(→ 8)：每次都覆盖一个**已占用**的 fd 8 */
    int opens = 0;
    for (int i = 0; i < 40; ++i) {
        const i64 t = open_hello();
        if (t < 3) { break; }
        const i64 d = usr::sys3(usr::Nr_dup3, static_cast<u64>(t), 8, 0);
        if (d != 8) { es("V14V INFO dup3 到 8 失败 = "); en(d); es("\n"); }
        (void)usr::sys1(usr::Nr_close, static_cast<u64>(t));
        ++opens;
    }
    info("已做 open+dup3(覆盖 fd 8) 的轮数", opens);

    /* ③ 降级是否可达 */
    i64 c = 0;
    i64 d = 0;
    const bool after = shared_offset("40 轮覆盖之后", &c, &d);
    mark("40 轮 dup3 覆盖之后，dup 仍共享偏移（降级路径不可达）", after, after ? 1 : 0);
    if (c >= 3) { (void)usr::sys1(usr::Nr_close, static_cast<u64>(c)); }
    if (d >= 3) { (void)usr::sys1(usr::Nr_close, static_cast<u64>(d)); }
    (void)usr::sys1(usr::Nr_close, 8);

    /* 给引导的 V10 门禁一个 fork（否则 make 的 `fork inherited` 判据会炸） */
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
