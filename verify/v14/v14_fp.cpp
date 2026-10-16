/**
 * @brief 独立探针 E：独立复核"浮点寄存器进入陷阱帧"这条决定。
 *
 * 为什么必须独立：`user/fp.cpp` 与 `user/chain.cpp` 是实现者自己写的浮点判据。
 * 这里用一组可独立推导的判据复验，全部落在 IEEE-754 的双精度位模式上：
 *   · `f8 = 42.0`（0x4045_0000_0000_0000）跨一次 `ecall` 必须原样存活
 *     则 帧里存了 f8（trap.S 的 fsd/fld，偏移 272+8*8=336）；
 *   · `fcsr.frm = 2`（向下舍入）跨一次 `ecall` 必须存活，且真的影响运算结果：
 *     动态舍入模式下 `1.0/3.0` 的位模式是
 *        RNE(0) 则 0x3FD5_5555_5555_5555      RDN(2) 则 0x3FD5_5555_5555_5554
 *     （两个值由主机上的 Python 独立算出：`math.nextafter(1/3, 0)`。）
 *     于是这一条同时证明"FS 已打开"与"fcsr 确实进了帧"（帧里特意含 fcsr 的理由）；
 *   · `clone` 之后子进程读 f8 必须仍是 42.0 则 帧拷贝必须含 FP 区。
 * fork 预算：1 次 clone。

 *
 * @resp    独立复核"浮点寄存器进入陷阱帧"这条决定：`f8` 与 `fcsr` 跨 `ecall` 存活，且舍入模式真的影响运算位模式。
 * @nonresp 不复用实现者自己的浮点判据；所有期望值由 IEEE-754 位模式独立推导。
 * @onfail  任一位模式与独立算出的值不符即判否（逐位比较，不做近似）。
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
/* 1.0/3.0：RNE 与 RDN 相同（因为最近的那个 double 本来就在 1/3 之下）——
 *   所以它只能证明"fdiv 真的在硬件上跑"，不能判别 frm。 */
inline constexpr u64 Bits_1_over_3 = 0x3FD5'5555'5555'5555ull;
/*  1.0/5.0：RNE 与 RDN 不同 则 才能判别"动态舍入模式是否真的生效"。
 *   两个值由主机上的 Python 用 `fractions.Fraction` 精确算出：
 *     RNE(1/5) = 0x3FC999999999999A   RDN(1/5) = 0x3FC9999999999999  */
inline constexpr u64 Bits_1_over_5_rne = 0x3FC9'9999'9999'999Aull;
inline constexpr u64 Bits_1_over_5_rdn = 0x3FC9'9999'9999'9999ull;

void check_fp_survives_trap() noexcept
{
    /* 1.  f8 = 42.0，做一次 ecall（getpid），读回来必须还是 42.0 */
    usr::fp_write_f8(usr::Fp_bits_42);
    mark("写到 f8 后立刻读回 == 42.0", usr::fp_read_f8() == usr::Fp_bits_42,
         static_cast<i64>(usr::fp_read_f8()));
    (void)usr::sys0(usr::Nr_getpid);
    mark("f8 跨一次 ecall 存活（帧存了 f8）",
         usr::fp_read_f8() == usr::Fp_bits_42, static_cast<i64>(usr::fp_read_f8()));

    /* 2.  fdiv 真的在硬件上跑（FS 已打开） */
    usr::fp_write_frm(0);                    /* RNE */
    const u64 a = v14v_div(One, Three);
    mark("1.0/3.0 == 0x3FD5555555555555（FPU 真的在执行）",
         a == Bits_1_over_3, static_cast<i64>(a));

    /* 3.  frm 真的生效：1.0/5.0 在 RNE/RDN 下必须不同 */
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
    begin("探针 E：ADR-0020 浮点判据的独立复核");

    check_fp_survives_trap();
    check_fork_inherits_fp();

    const int rc = finish();
    (void)usr::sys1(usr::Nr_exit, static_cast<u64>(rc));
    for (;;) { }
}
