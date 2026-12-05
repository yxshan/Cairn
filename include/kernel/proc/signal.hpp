#ifndef KERNEL_PROC_SIGNAL_HPP
#define KERNEL_PROC_SIGNAL_HPP

/**
 * @brief proc：信号 —— 待决位、动作表，以及投递所需的上下文大小。
 *
 * @resp    保存每个进程的信号状态（待决、阻塞、处理函数地址、动作标志），定义信号编号
 *          与两个哨兵值，并给出几个纯谓词（默认动作是否终止、是否不可捕获）以及
 *          被保存上下文的固定大小。
 * @nonresp 不决定"谁能给谁发信号"：授权规则由系统调用层按能力执行 —— `kill` 与
 *          `wait4` 的 `pid` 只在该调用者已持有的 `Cap<Process>` 中解析（参见 S5.3），
 *          非子进程返回 `ESRCH`，
 *          `kill(-1, sig)` 只广播给持有 `Signal` 权利者（参见 S5.3 与 ADR-0013）。
 *          所以本模块不提供"按 pid 查进程"的入口。
 * @onfail  本文件全是常量与纯谓词，没有失败路径；真正的失败（无此进程、无此信号）
 *          由系统调用层翻译成 errno。
 *
 * @note 投递机制（这就是 `sig_context_size()` 之所以取 544 的原因）：保存的上下文与
 *       `Trap_frame` 同形（`sizeof` = 544 字节，含浮点；参见 ADR-0020），
 *       所以 `rt_sigreturn` 不需要任何地址换算，把整份上下文抄回活动帧即可。
 * @note `rt_sigreturn` 是信号返回的唯一路径（参见 S5.3 第 633 行的原文）。
 * @see C1
 */

#include <kernel/cap/space.hpp>
#include <kernel/lib/core_cap.hpp>
#include <kernel/lib/types.hpp>

namespace kernel::proc {

inline constexpr lib::usize Nsig = 32;          // 1..31 有效

/* ---- 信号编号（Linux generic，riscv64 用同一套）---- */
enum class Sig : lib::u8 {
    None = 0,
    Hup = 1, Int = 2, Quit = 3, Ill = 4, Trap = 5, Abrt = 6, Bus = 7, Fpe = 8,
    Kill = 9, Usr1 = 10, Segv = 11, Usr2 = 12, Pipe = 13, Alrm = 14, Term = 15,
    Chld = 17, Cont = 18, Stop = 19, Tstp = 20, Ttin = 21, Ttou = 22, Urg = 23,
    Xcpu = 24, Xfsz = 25, Vtalrm = 26, Prof = 27, Winch = 28, Io = 29, Pwr = 30, Sys = 31,
};

/** @brief 两个哨兵（与 Linux 一致：0 = 默认，1 = 忽略）。 */
inline constexpr lib::u64 Sig_dfl = 0;
inline constexpr lib::u64 Sig_ign = 1;

//  ---- `Process` 能力对象类型（`cap::Kind::Process`）----
//
// `Signal` 与 `Wait` 是两种不同的权力 —— 这正是能力模型与"枚举 pid 就能操作"
// 的差别（同一条理由见 S3.7.3 末尾的注释，参见之）。

struct Process_obj {
    enum class R : lib::u16 { Signal = 1, Wait = 2, Spawn = 4 };

    struct Spec {
        lib::u16 mask = 0;   // F14
    };

    static constexpr Spec full() noexcept { return Spec{ 0x7 }; }
    static constexpr Spec only(R r) noexcept { return Spec{ static_cast<lib::u16>(r) }; }
    static constexpr Spec intersect(Spec a, Spec b) noexcept
    {
        return Spec{ static_cast<lib::u16>(a.mask & b.mask) };
    }
    static constexpr bool permits(Spec s, R r) noexcept
    {
        return (s.mask & static_cast<lib::u16>(r)) != 0;
    }

    static constexpr kernel::cap::Kind kind = kernel::cap::Kind::Process;

    struct CapFactory {
        template <lib::GenericSet G, auto S>
        [[nodiscard]] static constexpr lib::Cap<Process_obj, G, S>
        make(lib::Slot_id id, kernel::cap::Mint_token const&) noexcept
        {
            return lib::Cap<Process_obj, G, S>{ id };
        }
    };
};

/**
 * @brief 每个进程的信号状态（值类型：构造即冻结，靠整体替换来更新，参见 F3）。
 * @invariant 位下标即信号编号：`pending` 与 `blocked` 的第 i 位对应信号 i。
 * @invariant `handler` 与 `flags` 的下标是信号编号，覆盖全部 `Nsig` 项 ——
 *            所以按编号索引是安全的，不需要再做范围检查。
 */
struct Signal_state {
    lib::u32 pending  = 0;                  // F14：位 i = 信号 i 待决
    lib::u32 blocked  = 0;                  // 位 i = 信号 i 被阻塞
    lib::u64 handler[Nsig]{};               // 0 = SIG_DFL，1 = SIG_IGN，其余 = 用户地址
    lib::u64 flags[Nsig]{};                 // 内核侧 ksa 里的 sa_flags（回读 oldact 要用）
};

/**
 * @brief 投递信号时保存的上下文大小（字节）。
 * @return 恒为 544。
 * @note 它与 `Trap_frame` 同形（`sizeof(arch::Trap_frame)` = 544 B，含浮点；
 *       参见 ADR-0020），于是 `rt_sigreturn` 不需要任何地址换算 —— 整份抄回去就行。
 */
[[nodiscard]] constexpr lib::u64 sig_context_size() noexcept { return 544; }

/** @brief 该信号的默认动作：真 = 终止进程。 */
[[nodiscard]] constexpr bool sig_default_terminates(lib::u32 sig) noexcept
{
    /* 忽略类（Linux）：SIGCHLD(17) SIGURG(23) SIGWINCH(28) SIGCONT(18) —— v1 也忽略 SIGCONT */
    return !(sig == 17 || sig == 18 || sig == 23 || sig == 28);
}

/** @brief 不允许忽略/捕获的（`SIGKILL`/`SIGSTOP`）。 */
[[nodiscard]] constexpr bool sig_uncatchable(lib::u32 sig) noexcept
{
    return sig == 9 || sig == 19;
}

} // namespace kernel::proc

#endif
