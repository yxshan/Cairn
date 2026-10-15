/* ADR-0020 的验收程序：**U 态必须能用 F/D**。
 *
 * 为什么这个程序存在：t2 交付的静态 busybox 是**硬浮点**（`Tag_RISCV_arch` 含
 * `f2p2_d2p2`，`.text` 里 1686 条 FP 指令）。在 ADR-0020 之前 `boot.S` 把
 * `sstatus.FS` 清成 Off，用户态第一条 `fld`/`fadd.d` 就是非法指令。
 *
 * 它验四件事，每一件都是**独立的**、且都能在实现缺失时失败：
 *
 *   ① **FP 算术真的能跑**：`1.0/3.0*3.0 - 1.0 == 0`
 *      （FS=Off ⇒ `scause=0x2` + panic；见 P1 的原始日志）
 *   ② **f8 与 `fcsr.frm` 跨一次 trap 存活**：写 f8=42.0、frm=1（向零舍入），
 *      做一次 `write`（= 一次完整的 trap 保存/恢复），再读回来比对。
 *      只存 f0–f31 而丢 `fcsr` 的实现会在**这一条**上失败（528 那个方案的判据）。
 *   ③ **fork 继承 FP**：clone 之后子进程必须看到与父进程**相同**的 f8
 *      （POSIX：`fork` 继承浮点环境）。帧拷贝只抄 34 个字的实现会在这里失败。
 *   ④ **execve 重置 FP**：本程序带着 f8=42.0 去 execve `/bin/chain`，
 *      由 `chain` 在**自己的 `_start` 里**读 f8 并比对 —— 它必须是 0
 *      （POSIX：`execve` 重置浮点环境；Linux 的 `flush_thread()` 做的正是这件事）。
 *      ④ 的判据在 `chain.cpp` 里打印（"fp: execve reset f8 OK"）。
 *
 * 参数**原样转发**给 `/bin/chain` ⇒ 既有的"两次连续 execve"判据与 argv 门禁不变。 */

#include "sys.hpp"

namespace {

/* 让编译器**真的**生成 FP 算术：`volatile` 阻止常量折叠。
 * （t1 审计 §2.2 实测：clang 在 `-march=rv64gc -mabi=lp64 -O2` 下照样发 fadd.d/fmul.d。） */
[[nodiscard]] double fp_math() noexcept
{
    volatile double a = 1.0 / 3.0;
    volatile double b = a * 3.0;
    volatile double c = b - 1.0;
    return c;
}

void fail(const char* msg) noexcept
{
    usr::write_str("fp: FAIL — ");
    usr::write_str(msg);
    usr::write_str("\n");
    (void)usr::sys1(usr::Nr_exit, 1);
    for (;;) { }
}

} // namespace

extern "C" void _start(long argc, char** argv) noexcept
{
    (void)argc;

    usr::write_str("fp: U-mode FP probe start\n");

    /* ---- ① 浮点算术 ---- */
    const double v = fp_math();
    usr::write_str("fp: 1/3*3-1 = ");
    usr::write_num(static_cast<u64>(static_cast<long>(v * 1000.0)));
    usr::write_str(" (x1000，必须为 0)\n");
    if (v != 0.0) { fail("FP arithmetic gave a wrong result"); }

    /* ---- ② f8 与 fcsr 跨 trap 存活 ---- */
    usr::fp_write_f8(usr::Fp_bits_42);
    usr::fp_write_frm(1);                       /* frm = 1：向零舍入 */
    /* 下面这一句本身就是一次 ecall（一次完整的 trap：保存 + 恢复）。 */
    usr::write_str("fp: wrote f8=42.0, frm=1; now re-reading after a trap... ");

    const u64 f8 = usr::fp_read_f8();
    const u64 frm = usr::fp_read_frm();
    usr::write_str("f8="); usr::write_hex(f8);
    usr::write_str(" frm="); usr::write_num(frm);
    usr::write_str("\n");

    if (f8 != usr::Fp_bits_42) { fail("f8 did not survive a trap (FP save/restore missing)"); }
    if (frm != 1) { fail("fcsr.frm did not survive a trap (frame is missing fcsr)"); }
    usr::write_str("fp: f8 + fcsr survived a trap OK\n");

    /* ---- ③ fork 继承 FP ---- */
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

    /* ---- ④ 带着 f8=42.0 execve ⇒ 由 chain 读回来验证"exec 重置 FP" ---- */
    usr::write_str("fp: execve -> /bin/chain with f8 still ");
    usr::write_hex(usr::fp_read_f8());
    usr::write_str(" (chain 必须读到 0)\n");
    (void)usr::sys4(usr::Nr_execve, reinterpret_cast<u64>("/bin/chain"),
                    reinterpret_cast<u64>(argv), 0, 0);

    /* 只有失败才会走到这里 */
    fail("execve(/bin/chain) FAILED");
}
