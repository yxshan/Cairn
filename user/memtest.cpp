/** @brief V9 的内存系统调用验收程序：`mmap` / `munmap` / `brk` 的判据都在这里（@see S6.4 的 V9）。
 * @resp    ① 依次申请 1 / 16 / 128 MiB，逐字节写入后逐字节校验；② `brk` 推一段、读写、退回；
 *          ③ 越界的 `brk` 必须原值返回；④ 装不下的 `mmap` 必须报错。
 * @nonresp 不测文件与进程（那些在别的用户程序里）；freestanding、无标准库。
 * @onfail  每条判据失败就打印 `…FAILED` 并以各自的小整数退出码结束，让 `make test` 能看见。
 * @note    用户程序不能有 `.bss`：它虽然由装载器整页清零兜住，但链接脚本仍然 `ASSERT` 它为空 —— 少一层依赖。
 * @note    这是用户程序而不是内核代码：这里的 `reinterpret_cast` 与 ADR-0015 的禁令无关（@see ADR-0015）：
 *          那条禁令管的是 `src/` 下的内核代码，`tools/gates.py` 也只扫那里。 */
#include "sys.hpp"

namespace {

void write_mib(u64 mib) noexcept
{
    usr::write_num(mib);
    usr::write_str(" MiB\n");
}
// @brief 申请 `mib` MiB 的匿名私有映射，逐字节写入后逐字节校验，最后 `munmap` 归还；任一步失败返回 false。
// @pre   L3 的核心判据：写入值与下标绑定，所以"映射成功但页没真的接上"会当场露出来。
bool test_mib(u64 mib) noexcept
{
    const u64 len = mib * 1024 * 1024;
    const i64 a = usr::sys6(usr::Nr_mmap, 0, len, usr::Prot_read | usr::Prot_write,
                            usr::Map_private | usr::Map_anonymous, static_cast<u64>(-1), 0);
    if (a <= 0) { return false; }
// 写入值取 i 的低 8 位：若整页都指向同一个物理帧（或映射是假的），第二遍逐字节校验会立刻不等。
    auto* const p = reinterpret_cast<unsigned char*>(static_cast<u64>(a));
    for (u64 i = 0; i < len; ++i) { p[i] = static_cast<unsigned char>(i); }
    for (u64 i = 0; i < len; ++i) {
        if (p[i] != static_cast<unsigned char>(i)) { return false; }
    }
    return usr::sys2(usr::Nr_munmap, static_cast<u64>(a), len) == 0;
}

} // namespace

extern "C" void _start(long argc, char** argv) noexcept
{
    (void)argc; (void)argv;
    // V8 的判据：这一行出现在串口上就证明 U 态程序真的跑起来了（@see S6.4 的 V8）。
    usr::write_str("hello from U-mode\n");
// 128 MiB 是这三级里关键的那一级（单个大分配）：机器内存因此定在 512 MiB —— 128 MiB 的机器装不下。
    // ① 依次 1 / 16 / 128 MiB —— S6.4 的 V9 判据（@see Makefile 的 RAM_MB）。
#if CAIRN_MEMTEST_FAST
    // 迭代模式：跳过 128 MiB（最慢的一段）；`make test` 用默认的完整模式（FAST=0），判据不变。
    const u64 sizes[3] = { 1, 16, 16 };
#else
    const u64 sizes[3] = { 1, 16, 128 };
#endif
    for (unsigned k = 0; k < 3; ++k) {
        write_mib(sizes[k]);
        if (!test_mib(sizes[k])) {
            usr::write_str("memtest FAILED\n");
            (void)usr::sys1(usr::Nr_exit, 1);
        }
    }
// `brk` 的返回语义是"新的堆顶"而非"成功与否"：三条子判据各打一行 FAILED，退出码 2/3/4/5 分开。
    // ② `brk`：成功推一段、读写、再退回
    const i64 b0 = usr::sys1(usr::Nr_brk, 0);
    if (b0 <= 0) { usr::write_str("brk query FAILED\n"); (void)usr::sys1(usr::Nr_exit, 2); }
// 先单独查一次 b0：后面每一步都拿它当基准（`brk(0)` 是查询，不改堆顶）。
    const i64 b1 = usr::sys1(usr::Nr_brk, static_cast<u64>(b0) + 64 * 1024);
    if (b1 != static_cast<i64>(static_cast<u64>(b0) + 64 * 1024)) {
        usr::write_str("brk grow FAILED\n"); (void)usr::sys1(usr::Nr_exit, 3);
    }
    {
        auto* const hp = reinterpret_cast<unsigned char*>(static_cast<u64>(b0));
        for (u64 i = 0; i < 64 * 1024; ++i) { hp[i] = static_cast<unsigned char>(i); }
        for (u64 i = 0; i < 64 * 1024; ++i) {
            if (hp[i] != static_cast<unsigned char>(i)) {
                usr::write_str("brk rw FAILED\n"); (void)usr::sys1(usr::Nr_exit, 4);
            }
        }
    }
    if (usr::sys1(usr::Nr_brk, static_cast<u64>(b0)) != b0) {
        usr::write_str("brk shrink FAILED\n"); (void)usr::sys1(usr::Nr_exit, 5);
    }

    // ③ 越界的 `brk` 必须返回原值（判据："耗尽时 brk 返回原值"）。
// V14 重排（@see `vm/addr.hpp`）：堆区间从 `[1 MiB, 4 MiB)` 变成 `[32 MiB, 64 MiB)` ——
// 旧的 `+8 MiB` 探针在新布局里是合法的，于是这条判据会假失败；改成 `+64 MiB`（超出 32 MiB
// 宽的堆区间）就必须失败，判据的语义不变。
    if (usr::sys1(usr::Nr_brk, static_cast<u64>(b0) + 64 * 1024 * 1024) != b0) {
        usr::write_str("brk overshoot FAILED\n"); (void)usr::sys1(usr::Nr_exit, 6);
    }

    // ④ 装不下的 `mmap` 必须报错：4 GiB 远大于 1 GiB 的用户窗口，只可能回负数。
    if (usr::sys6(usr::Nr_mmap, 0, 4ull * 1024 * 1024 * 1024, usr::Prot_read | usr::Prot_write,
                  usr::Map_private | usr::Map_anonymous, static_cast<u64>(-1), 0) >= 0) {
        usr::write_str("mmap overshoot FAILED\n"); (void)usr::sys1(usr::Nr_exit, 7);
    }

    usr::write_str("memtest OK\n");
    (void)usr::sys1(usr::Nr_exit, 0);
    for (;;) { }
}
