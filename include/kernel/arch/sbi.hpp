#ifndef KERNEL_ARCH_SBI_HPP
#define KERNEL_ARCH_SBI_HPP

/**
 * @brief SBI 调用封装（arch 模块的内部机制）。
 *
 * @resp    用 `ecall` 把 SBI 的扩展 ID（EID）与功能 ID（FID）送给 M 态固件，
 *          并把返回的两个寄存器拆成 error / value 字段；同时给出本模块用到的三个 EID。
 * @nonresp 不解释各 EID 的语义（那是 SBI 规范的事），不重试、不重填参数：
 *          错误码原样交给调用方判断。
 * @onfail  调用本身不抛异常：失败只体现在 `Sbi_ret::error` 里
 *          （0 表示成功，负值是 SBI 错误码）。调用方必须自己检查。
 *
 * @note 为什么早期控制台走 SBI：这样 arch 就不必知道任何设备地址（参见 ADR-0017 §3）。
 * @irq  `ecall` 是同步陷入：本函数自身不等待，但固件侧的耗时不可控，
 *       因此不要在中断上下文里调用。
 */

#include <kernel/lib/types.hpp>

namespace kernel::arch {

/* 本模块用到的三个 SBI 扩展 ID。后两个直接写成 4 字节 ASCII
 * —— 固件把 "DBCN"/"SRST" 这两个词本身当作扩展名，写成数值就一眼能对上。 */
inline constexpr lib::u64 Sbi_eid_console_putchar = 0x01;          // legacy
inline constexpr lib::u64 Sbi_eid_debug_console   = 0x4442'434E;   // "DBCN"
inline constexpr lib::u64 Sbi_eid_srst            = 0x5352'5354;   // "SRST"

/**
 * @brief SBI 调用的返回值：错误码与附加值。
 */
struct Sbi_ret {
    lib::i64 error;   // 0 = 成功；负值为 SBI 错误码
    lib::i64 value;   // 该 EID/FID 定义的返回值（与 error 同时有效）
};

/**
 * @brief 发起一次 SBI 调用。
 *
 * @param[in] eid 扩展 ID。
 * @param[in] fid 功能 ID。
 * @param[in] a0  第一个参数（含义由 EID/FID 定义）。
 * @param[in] a1  第二个参数。
 * @param[in] a2  第三个参数。
 * @return `error` 为 0 表示成功，非 0 时 `value` 无意义。
 *
 * @pre  运行在能执行 `ecall` 的特权级上，且固件已就位（引导期之后恒成立）。
 * @post 成功时内存与设备状态按 EID 的定义被改变；本函数不做任何缓存。
 */
[[nodiscard]] inline Sbi_ret sbi_call(lib::u64 eid, lib::u64 fid,
                                     lib::u64 a0 = 0, lib::u64 a1 = 0,
                                     lib::u64 a2 = 0) noexcept
{
    // SBI 的参数寄存器是 ABI 固定的（a0/a1/a2 传参，a6/a7 传 FID/EID），
    // 所以必须用 register ... asm("...") 显式绑定；交给编译器自行分配就会传错寄存器。
    register lib::u64 x10 asm("a0") = a0;
    register lib::u64 x11 asm("a1") = a1;
    register lib::u64 x12 asm("a2") = a2;
    register lib::u64 x16 asm("a6") = fid;
    register lib::u64 x17 asm("a7") = eid;
    // a0/a1/a2 既是输入也要回收返回值，所以用读写约束 "+r"；a6/a7 只读，用 "r"。
    // "memory" 不能省：被调用的固件可能改内存（控制台输出、关机前的收尾），
    // 没有它编译器会把前后访存挪到 ecall 的另一侧。
    asm volatile("ecall"
                 : "+r"(x10), "+r"(x11), "+r"(x12)
                 : "r"(x16), "r"(x17)
                 : "memory");
    // SBI 规定 a0 返回 error、a1 返回 value，这里按该约定拆开并转成有符号数
    // （错误码是负值，用无符号会读成大正数）。
    return Sbi_ret{ static_cast<lib::i64>(x10), static_cast<lib::i64>(x11) };
}

} // namespace kernel::arch

#endif
