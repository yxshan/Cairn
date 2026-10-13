#ifndef KERNEL_ARCH_SBI_HPP
#define KERNEL_ARCH_SBI_HPP

/* SBI 调用封装（arch 模块的内部机制）。
 * ADR-0017 §3：早期控制台走 SBI —— arch 因此不必知道任何设备地址。*/

#include <kernel/lib/types.hpp>

namespace kernel::arch {

inline constexpr lib::u64 Sbi_eid_console_putchar = 0x01;          // legacy
inline constexpr lib::u64 Sbi_eid_debug_console   = 0x4442'434E;   // "DBCN"
inline constexpr lib::u64 Sbi_eid_srst            = 0x5352'5354;   // "SRST"

struct Sbi_ret {
    lib::i64 error;
    lib::i64 value;
};

[[nodiscard]] inline Sbi_ret sbi_call(lib::u64 eid, lib::u64 fid,
                                     lib::u64 a0 = 0, lib::u64 a1 = 0,
                                     lib::u64 a2 = 0) noexcept
{
    register lib::u64 x10 asm("a0") = a0;
    register lib::u64 x11 asm("a1") = a1;
    register lib::u64 x12 asm("a2") = a2;
    register lib::u64 x16 asm("a6") = fid;
    register lib::u64 x17 asm("a7") = eid;
    asm volatile("ecall"
                 : "+r"(x10), "+r"(x11), "+r"(x12)
                 : "r"(x16), "r"(x17)
                 : "memory");
    return Sbi_ret{ static_cast<lib::i64>(x10), static_cast<lib::i64>(x11) };
}

} // namespace kernel::arch

#endif
