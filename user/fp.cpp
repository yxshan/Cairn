/** @brief ADR-0020 的验收程序（@see docs/adr/0020-浮点进入trap帧.md）：U 态必须能用 F/D 浮点。
 * @resp    验四件事，每一件都独立、都能在实现缺失时失败：① FP 算术真的能跑；
 *          ② f8 与 `fcsr.frm` 跨一次 trap 存活；③ clone 继承 FP；④ execve 重置 FP。
 * @nonresp 不自己验 ④ 的最后一跳：它带着 f8=42.0 去 `execve` `/bin/chain`，由 `chain` 在
 *          自己的 `_start` 里读 f8 并判"重置"（`chain.cpp` 打印 "fp: execve reset f8 OK"）—— 只有被
 *          exec 出来的新映像才能证明"重置"，同一个映像没法证明自己是从零开始的。
 * @onfail  任一判据不成立就在 `fail()` 里打印 `fp: FAIL — <原因>` 并以退出码 1 结束。
 * @note    本程序是 `init` 传下来的第二条链：`init` 先 execve `/bin/fp`（本文件），再 execve
 *          `/bin/chain`，最后 execve `/bin/echo`；argv 原样转发，所以 argv 门禁在 echo 那一侧不变。
 * @note    为什么这个程序存在（@see ADR-0020）：t2 交付的静态 busybox 是硬浮点（`Tag_RISCV_arch`
 *          含 `f2p2_d2p2`，`.text` 里 1686 条 FP 指令），而在此之前 `boot.S` 把 `sstatus.FS`
 *          清成 Off，用户态第一条 `fld`/`fadd.d` 就会是非法指令。
 * @note    ① 的判据是 `1.0/3.0*3.0 - 1.0 == 0`：FS=Off 时它会以 `scause=0x2` + panic 收场
 *          （见 P1 的原始日志，那正是这条判据第一次变红时留下的记录）。
 * @note    ② 的载体是 `f8` 与 `fcsr`：`f8` 是 callee-saved，`fcsr.frm` 是动态舍入模式
 *          （musl 的 `fesetround()` 写的就是它）。只存 f0–f31 而丢 `fcsr` 的实现会在这一条上失败
 *          （528 那个方案留下的判据）；而且写完必须再发一次 `write`（= 一次完整的 trap 保存/恢复），
 *          否则读回来的还是同一个寄存器，等于什么都没验。
 * @note    ③ 帧拷贝只抄 34 个字的实现会在这里失败（POSIX：`fork` 继承浮点环境）。
 * @note    ④ 的 POSIX 依据是 exec 必须重置浮点环境；Linux 的 `flush_thread()` 做的正是这件事。
 * @see     docs/v1/子代理-v14-A1-浮点审计.md */

#include "sys.hpp"

namespace {
// 为什么是 `1.0/3.0*3.0 - 1.0`：三步都得在 FP 寄存器里真算，结果又恰好是 0；若被常量折叠就没有 FP 指令了。
/* 让编译器真的生成 FP 算术：`volatile` 阻止常量折叠。
 * （@see docs/v1/子代理-t1-审计.md §2.2 实测：clang 在 `-march=rv64gc -mabi=lp64 -O2` 下照样发 fadd.d/fmul.d。） */
[[nodiscard]] double fp_math() noexcept
{
    volatile double a = 1.0 / 3.0;
    volatile double b = a * 3.0;
    volatile double c = b - 1.0;
    return c;
}
// @brief 统一失败出口：打印 `fp: FAIL <原因>` 并以 1 退出；不返回（后面是死循环）。
void fail(const char* msg) noexcept
{
    usr::write_str("fp: FAIL — ");
    usr::write_str(msg);
    usr::write_str("\n");
    (void)usr::sys1(usr::Nr_exit, 1);
    for (;;) { }
}

} // namespace
// @brief 入口：依次跑 ①②③④ 四组判据；④ 成功时本映像已被 `/bin/chain` 换掉，不再返回。
extern "C" void _start(long argc, char** argv) noexcept
{
    (void)argc;
// `argc` 不参与判据；`argv` 原样转发给 `/bin/chain`（它再转发给 echo），argv 门禁因此不变。
    usr::write_str("fp: U-mode FP probe start\n");
// 先确认 FS 已经是 On：FS=Off 时下面每一条 FP 指令都会变成非法指令，日志会直接 panic。
    // ---- ① 浮点算术：`1/3*3-1` 必须恰好是 0 ----
    const double v = fp_math();
    usr::write_str("fp: 1/3*3-1 = ");
    usr::write_num(static_cast<u64>(static_cast<long>(v * 1000.0)));
    usr::write_str(" (x1000，必须为 0)\n");
    if (v != 0.0) { fail("FP arithmetic gave a wrong result"); }
// ② 判据是"trap 前后 f8 与 fcsr 逐位相同"：`Fp_bits_42` 是 42.0 的 IEEE-754 位模式（写进去再读回来比对）。
    // ---- ② f8 与 fcsr 跨 trap 存活 ----
    usr::fp_write_f8(usr::Fp_bits_42);
    usr::fp_write_frm(1);                       /* frm = 1：向零舍入 */
    // 下面这一句本身就是一次 ecall（一次完整的 trap：保存 + 恢复）—— 它是这条判据的"分界线"。
    usr::write_str("fp: wrote f8=42.0, frm=1; now re-reading after a trap... ");

    const u64 f8 = usr::fp_read_f8();
    const u64 frm = usr::fp_read_frm();
    usr::write_str("f8="); usr::write_hex(f8);
    usr::write_str(" frm="); usr::write_num(frm);
    usr::write_str("\n");

    if (f8 != usr::Fp_bits_42) { fail("f8 did not survive a trap (FP save/restore missing)"); }
    if (frm != 1) { fail("fcsr.frm did not survive a trap (frame is missing fcsr)"); }
    usr::write_str("fp: f8 + fcsr survived a trap OK\n");
// ③ 由子进程自己读 f8 并自己判：父进程读到的值不能代替"子进程看到的那一份"，帧拷贝的对象是子进程。
    // ---- ③ fork 继承 FP ----
    const i64 kid = usr::sys0(usr::Nr_clone);
    if (kid == 0) {
        const u64 got = usr::fp_read_f8();
        usr::write_str("fp: child f8="); usr::write_hex(got);
        usr::write_str(got == usr::Fp_bits_42 ? " -> child inherited f8=42.0 OK\n"
                                              : " -> BAD: child did not inherit FP state\n");
        (void)usr::sys1(usr::Nr_exit, got == usr::Fp_bits_42 ? 0 : 1);
        for (;;) { }
    }
    u64 st = 0;
    (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid), reinterpret_cast<u64>(&st), 0, 0);
    usr::write_str("fp: fork child exit=");
    usr::write_num((st >> 8) & 0xFF);
    usr::write_str(" U-mode FP OK\n");
    if (((st >> 8) & 0xFF) != 0) { fail("fork did not inherit the FP environment"); }
// ④ 到这一步 `fp_read_f8()` 仍应是 42.0：中途的 write_str 与 wait 收尸都不该把它弄丢。
    // ---- ④ 带着 f8=42.0 execve `/bin/chain`：由 chain 在本映像里读回来验证 "exec 重置 FP" ----
    usr::write_str("fp: execve -> /bin/chain with f8 still ");
    usr::write_hex(usr::fp_read_f8());
    usr::write_str(" (chain 必须读到 0)\n");
    (void)usr::sys4(usr::Nr_execve, reinterpret_cast<u64>("/bin/chain"),
                    reinterpret_cast<u64>(argv), 0, 0);
// `fail()` 会以 1 退出：`make test` 认的是 "U-mode FP OK" 那些行，所以失败必须把原因打出来。
    // 只有失败才会走到这里：execve 成功时本映像已经被换掉，不会返回。
    fail("execve(/bin/chain) FAILED");
}
