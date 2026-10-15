/* ★ verifier t8 的独立探针 E：**ADR-0020（浮点进入 trap 帧）的独立复核**。
 *
 * 为什么必须独立：t6 的 `user/fp.cpp` + `user/chain.cpp` 是**实现者自己**写的 FP 判据。
 * 这里用一组**可独立推导**的判据复验，全部落在 IEEE-754 的双精度位模式上：
 *   · `f8 = 42.0`（0x4045_0000_0000_0000）跨一次 `ecall` 必须原样存活
 *     ⇒ 帧里存了 f8（trap.S 的 fsd/fld，偏移 272+8*8=336）；
 *   · `fcsr.frm = 2`（向下舍入）**跨一次 `ecall`** 必须存活，且**真的影响运算结果**：
 *     动态舍入模式下 `1.0/3.0` 的位模式是
 *        RNE(0) → 0x3FD5_5555_5555_5555      RDN(2) → 0x3FD5_5555_5555_5554
 *     （两个值由**主机上的 Python** 独立算出：`math.nextafter(1/3, 0)`。）
 *     ⇒ 这一条同时证明"FS 已打开"与"fcsr 确实进了帧"（ADR-0020 特意含 fcsr 的理由）；
 *   · `clone` 之后子进程读 f8 必须仍是 42.0 ⇒ 帧拷贝必须含 FP 区。
 * fork 预算：1 次 clone。
 */

#include "probe.hpp"

using namespace v14v;

namespace {

extern "C" u64 __attribute__((noinline)) v14v_div(u64 x, u64 y) noexcept
{
    u64 out = 0;
    asm volatile(
        "fmv.d.x f0, %1\n\t"
        "fmv.d.x f1, %2\n\t"
        "fdiv.d  f2, f0, f1\n\t"
        "fmv.x.d %0, f2\n\t"
        : "=r"(out)
        : "r"(x), "r"(y)
        : "f0", "f1", "f2");
    return out;
}

[[nodiscard]] u64 read_fcsr() noexcept
{
    u64 v = 0;
    asm volatile("csrr %0, fcsr" : "=r"(v));
    return v;
}

inline constexpr u64 One = 0x3FF0'0000'0000'0000ull;
inline constexpr u64 Three = 0x4008'0000'0000'0000ull;
inline constexpr u64 Five = 0x4014'0000'0000'0000ull;
/* 1.0/3.0：RNE 与 RDN **相同**（因为最近的那个 double 本来就在 1/3 之下）——
 *   所以它只能证明"fdiv 真的在硬件上跑"，不能判别 frm。 */
inline constexpr u64 Bits_1_over_3 = 0x3FD5'5555'5555'5555ull;
/* ★ 1.0/5.0：RNE 与 RDN **不同** ⇒ 才能判别"动态舍入模式是否真的生效"。
 *   两个值由**主机上的 Python** 用 `fractions.Fraction` 精确算出：
 *     RNE(1/5) = 0x3FC999999999999A   RDN(1/5) = 0x3FC9999999999999  */
inline constexpr u64 Bits_1_over_5_rne = 0x3FC9'9999'9999'999Aull;
inline constexpr u64 Bits_1_over_5_rdn = 0x3FC9'9999'9999'9999ull;

void check_fp_survives_trap() noexcept
{
    /* ① f8 = 42.0，做一次 ecall（getpid），读回来必须还是 42.0 */
    usr::fp_write_f8(usr::Fp_bits_42);
    mark("写到 f8 后立刻读回 == 42.0", usr::fp_read_f8() == usr::Fp_bits_42,
         static_cast<i64>(usr::fp_read_f8()));
    (void)usr::sys0(usr::Nr_getpid);
    mark("f8 跨一次 ecall 存活（帧存了 f8）",
         usr::fp_read_f8() == usr::Fp_bits_42, static_cast<i64>(usr::fp_read_f8()));

    /* ② fdiv 真的在硬件上跑（FS 已打开） */
    usr::fp_write_frm(0);                    /* RNE */
    const u64 a = v14v_div(One, Three);
    mark("1.0/3.0 == 0x3FD5555555555555（FPU 真的在执行）",
         a == Bits_1_over_3, static_cast<i64>(a));

    /* ③ frm 真的生效：1.0/5.0 在 RNE/RDN 下**必须不同** */
    const u64 b = v14v_div(One, Five);
    mark("1.0/5.0 在 RNE 下 = 0x3FC999999999999A", b == Bits_1_over_5_rne,
         static_cast<i64>(b));
    usr::fp_write_frm(2);                    /* RDN（向下舍入） */
    const u64 c = v14v_div(One, Five);
    mark("1.0/5.0 在 RDN 下 = 0x3FC9999999999999（动态舍入模式真的生效）",
         c == Bits_1_over_5_rdn, static_cast<i64>(c));
    info("fcsr（含 fflags）", static_cast<i64>(read_fcsr() & 0x1Full));
    (void)usr::sys0(usr::Nr_getpid);
    mark("fcsr.frm 跨一次 ecall 存活（帧里必须含 fcsr）",
         usr::fp_read_frm() == 2, static_cast<i64>(usr::fp_read_frm()));
    usr::fp_write_frm(0);                    /* 复位成 RNE，别影响别的代码 */
}

void check_fork_inherits_fp() noexcept
{
    usr::fp_write_f8(usr::Fp_bits_42);
    const i64 kid = usr::sys0(usr::Nr_clone);
    if (kid < 0) { mark("clone 成功（FP 继承判据的前提）", false, kid); return; }
    if (kid == 0) {
        const u64 f8 = usr::fp_read_f8();
        (void)usr::sys1(usr::Nr_exit, f8 == usr::Fp_bits_42 ? 0u : 1u);
        for (;;) { }
    }
    u64 st = 0;
    (void)usr::sys4(usr::Nr_wait4, static_cast<u64>(kid), reinterpret_cast<u64>(&st), 0, 0);
    const i64 code = static_cast<i64>((st >> 8) & 0xFF);
    mark("fork 之后子进程读到 f8 == 42.0（clone 的帧拷贝含 FP 区）", code == 0, code);
}

} // namespace

extern "C" void _start(long argc, char** argv) noexcept
{
    (void)argc;
    (void)argv;
    begin("探针 E：ADR-0020 浮点判据的独立复核");

    check_fp_survives_trap();
    check_fork_inherits_fp();

    const int rc = finish();
    (void)usr::sys1(usr::Nr_exit, static_cast<u64>(rc));
    for (;;) { }
}
