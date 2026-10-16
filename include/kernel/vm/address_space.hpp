#ifndef KERNEL_VM_ADDRESS_SPACE_HPP
#define KERNEL_VM_ADDRESS_SPACE_HPP

/**
 * @brief vm：地址空间与页表映射（参见 V4）。
 *
 * @resp    建立与解除映射、按需分配中间层页表帧、用户栈与信号蹦床页的映射、
 *          改页权限，以及 `brk`/`mmap`/`munmap` 的机制与用户指针校验。
 * @nonresp 不碰页表内存本身：读写字面量在 `arch`（即 `arch/riscv64/mem.hpp`；
 *          只有 `arch` 允许做 `reinterpret_cast`，参见 ADR-0015 §1.5）。
 *          也不实现按需分页与 COW。
 * @onfail  失败返回 `Map_err`，由调用方翻译成 errno；部分成功必须回滚的路径
 *          （`brk`、`mmap`）在实现里逐页回滚，不留半个区间。
 *
 * @invariant `Address_space` 是无权利对象类型（两个之一，另一个是 `Thread`），
 *            它的 `Spec` 退化为零掩码单值类型（参见 ADR-0010 §2.4）：
 *            `full() == {}`、`intersect` 返回自身、没有 `permits`。
 *            "持有即全权"由 `cap` 的运行期闸门自然满足：`rights == 0` 时任何请求
 *            都被 `mask_subset_of` 覆盖。
 */

#include <kernel/arch/mem.hpp>
#include <kernel/cap/space.hpp>
#include <kernel/lib/core_cap.hpp>
#include <kernel/lib/core_optional.hpp>
#include <kernel/lib/core_result.hpp>
#include <kernel/lib/types.hpp>
#include <kernel/vm/phys.hpp>

namespace kernel::vm {

/**
 * @brief 映射操作的失败原因。
 * @note 每种都对应不同的调用方动作（回 EFAULT、EINVAL、ENOMEM 还是重试），
 *       合成一个大类就没法翻译 errno。
 */
enum class Map_err : lib::u8 {
    Bad_flags,       // 非法组合（如 W 而无 R，或三种权限全无）
    Misaligned,      // va 或 pa 未按页对齐
    Out_of_window,   // ★ ADR-0011 §1.2：用户映射必须落在用户窗口内
    No_frame,        // 页表帧分配失败，或地址空间未创建
    Already_mapped,  // 该 va 已有叶映射（v1 不支持覆盖）
    Not_mapped,      // 该 va 没有叶映射
    Huge_page,       // 撞上大页（v1 不创建也不支持）
};

/**
 * @brief 一次映射要给的权限位。
 * @invariant 合法性由 `pte_bits_for` 判定（例如写必须有读），本结构本身不检查。
 */
struct Map_flags {
    bool read    = false;   // F14
    bool write   = false;
    bool execute = false;
    bool user    = false;
};

/**
 * @brief 一个地址空间：根页表帧加上 `brk`/`mmap` 的游标。
 * @invariant `root.raw == 0` 表示"未创建"：任何映射操作都会返回 `No_frame`。
 */
struct Address_space {
    Phys_addr root = {};    // 根页表帧的物理地址；raw == 0 表示未创建
    lib::u64  brk      = 0; // F14：`brk` 当前断点；0 = 还没用过（首次查询时给起点）
    lib::u64  mmap_top = 0; // F14：`mmap` 的 bump 指针；0 = 还没用过

    /* 无权利对象类型（参见 S3.7.3），Spec 按 ADR-0010 §2.4 退化（参见之）*/
    static constexpr kernel::cap::Kind kind = kernel::cap::Kind::AddressSpace;

    struct Spec {
        lib::u16 mask = 0;   // 恒为 0：无权利
    };
    static constexpr Spec full() noexcept { return Spec{}; }
    static constexpr Spec intersect(Spec, Spec) noexcept { return Spec{}; }

    struct CapFactory {
        template <lib::GenericSet G, auto S>
        [[nodiscard]] static constexpr lib::Cap<Address_space, G, S>
        make(lib::Slot_id id, kernel::cap::Mint_token const&) noexcept
        {
            return lib::Cap<Address_space, G, S>{ id };
        }
    };
};

/* ---- 纯核心（`src/vm/core_map.cpp`；分层依据参见 F1 与 ADR-0019 §1.2）---- */

/**
 * @brief 把权限标志转成叶 PTE 的位，并顺带做合法性判定。
 * @param[in] f 权限标志。
 * @return 成功返回 PTE 的位组合；非法组合（如写而无读、三种权限全无）返回 `Bad_flags`。
 * @note 硬件要求写权限必须伴随读权限，所以这里不能只做位映射。
 */
[[nodiscard]] lib::Result<lib::u64, Map_err> pte_bits_for(Map_flags f) noexcept;

/* ---- 副作用外壳（`src/vm/address_space.cpp`）---- */

/** @brief 当前地址空间（`satp` 指向的那张表）。
 * 往它里面 map 会立刻对当前 hart 生效。 */
[[nodiscard]] Address_space current_address_space() noexcept;

/** @brief 建一个用户可用的地址空间：新根表 + 克隆内核那半张根表。
 *
 * ⚠️ 这就是记录里点名的那笔债（参见 V4）：不克隆内核映射的话，
 *    一旦 `satp` 切过去，内核自己就跑不动了（它的代码/数据/直映射都不在新表里）。
 *    做法是把根表的上半部分（VPN2 ≥ `USER_LIMIT >> 30`）整段复制过来 ——
 *    不去逐个算"哪几项是内核的"，因为那要靠人记住常量，而整段复制是结构性的。 */
[[nodiscard]] lib::Result<Address_space, Map_err> create_user_address_space() noexcept;

/** @brief 新建地址空间：取一个帧当根表并清零。 */
[[nodiscard]] lib::Result<Address_space, Map_err> create_address_space() noexcept;

/** @brief 建立映射。会按需分配中间层页表帧。 */
[[nodiscard]] lib::Result<lib::Unit, Map_err>
map(Address_space& as, lib::u64 va, Phys_addr pa, Map_flags f) noexcept;

/** @brief 解除映射（只清叶；v1 不回收空的中间表）。 */
[[nodiscard]] lib::Result<lib::Unit, Map_err> unmap(Address_space& as, lib::u64 va) noexcept;

/* ---- 用户内存：`brk` / `mmap` / `munmap` 的机制（参见 V9）---- */

/** @brief 设置 `brk`。`new_brk == 0` 表示只查询。
 * 增长时逐页映射；任何一页失败都回滚到原值（判据见 S6.4 与 V9，参见之：
 * "耗尽时 `brk` 返回原值"）。返回设置后的 `brk` 或错误。 */
[[nodiscard]] lib::Result<lib::u64, Map_err> brk_set(Address_space& as, lib::u64 new_brk) noexcept;

/** @brief 在 mmap 区向上找位置，分配并映射 `len` 字节（按页取整）。返回起始 VA。
 * 失败时回滚已映射的那些页。 */
[[nodiscard]] lib::Result<lib::u64, Map_err> mmap_anon(Address_space& as, lib::u64 len) noexcept;

/** @brief 解除 `[va, va+len)` 并回收其中已映射的帧。 */
[[nodiscard]] lib::Result<lib::Unit, Map_err>
munmap_anon(Address_space& as, lib::u64 va, lib::u64 len) noexcept;

/** @brief 给一个地址空间配上用户栈（`USER_STACK_PAGES` 页），返回栈顶。 */
[[nodiscard]] lib::Result<lib::u64, Map_err> map_user_stack(Address_space& as) noexcept;

/** @brief 映射信号返回蹦床页（`USER_TRAMPOLINE`，只读可执行）。
 * 内容是两条指令：`addi a7,zero,139` + `ecall` —— 信号处理器返回后落到这里，
 * 由它发起 `rt_sigreturn`。每个用户地址空间一份（`execve` 换空间时要重新映射）。 */
[[nodiscard]] lib::Result<lib::Unit, Map_err> map_signal_trampoline(Address_space& as) noexcept;

/** @brief 改一段已映射用户页的权限（`mprotect` 的机制）。
 * 只改叶 PTE 的 R/W/X 位，不搬页、不实现 COW：`[va, va+len)` 里每一页都必须
 * 已有 U=1 的叶映射，否则回 `Not_mapped`（调用点翻译成 `-ENOMEM`）。
 * `w == true` 时同时置 R（RISC-V 不允许 W 而无 R）。 */
[[nodiscard]] lib::Result<lib::Unit, Map_err>
protect(Address_space& as, lib::u64 va, lib::u64 len, Map_flags f) noexcept;

/* ---- 当前用户地址空间（由模块持有，避免裸指针跨越接口）---- */

/** @brief 装载当前用户地址空间（组合根在进用户态前调用）。按值传。 */
void install_user_space(Address_space as) noexcept;
/// @brief 当前是否已经装了一个用户地址空间。
[[nodiscard]] bool  user_space_installed() noexcept;
/// @brief 当前用户地址空间的根页表物理地址（诊断用）。
[[nodiscard]] lib::u64 user_space_root() noexcept;
/// @brief 对"当前用户地址空间"的 `brk` 操作（语义同 `brk_set`）。
[[nodiscard]] lib::Result<lib::u64, Map_err> user_brk(lib::u64 new_brk) noexcept;
/// @brief 对"当前用户地址空间"的匿名映射（语义同 `mmap_anon`）。
[[nodiscard]] lib::Result<lib::u64, Map_err> user_mmap(lib::u64 len) noexcept;
/// @brief 对"当前用户地址空间"的解除映射（语义同 `munmap_anon`）。
[[nodiscard]] lib::Result<lib::Unit, Map_err> user_munmap(lib::u64 va, lib::u64 len) noexcept;
/** @brief 卸载（离开用户态后调用；同时把 `satp` 换回引导页表）。 */
void uninstall_user_space() noexcept;

/** @brief 查该 va 的叶 PTE（诊断与验收用）。 */
[[nodiscard]] lib::Optional<lib::u64> pte_at(Address_space const& as, lib::u64 va) noexcept;
/// @brief 该 va 是否有叶映射（不区分 U 位，所以不能用来校验用户指针）。
[[nodiscard]] bool is_mapped(Address_space const& as, lib::u64 va) noexcept;

/* ---- 用户指针校验（参见 P0-6）----
 *
 * 为什么必须有它：`arch::copy_from_user` / `copy_to_user` 只切 `sstatus.SUM`，
 * 不做任何地址校验 —— 而 `SUM` 管的是"U=1 的页能否被 S 模式访问"，
 * U=0 的内核页本来就允许 S 模式访问。于是"用户给的地址"直接落到内核内存上，
 * 一条系统调用就能读写内核（旧实现里 `read` 完全没校验过 `a1`）。
 *
 * 判据（逐条都要满足，任一不满足返回 false，调用点因此回 `-EFAULT`）：
 *   · `[uva, uva+len)` 不跨出用户窗口，且不与 `uva` 回绕；
 *   · 覆盖到的每一页都有叶 PTE，且该叶是 U=1（`is_mapped` 只说明"有叶"，
 *     U=0 的内核映射也会让它返回真 —— 那正是这个洞的上一版）；
 *   · `write == true` 时该叶必须可写。 */
[[nodiscard]] bool user_ok(lib::u64 uva, lib::u64 len, bool write) noexcept;

} // namespace kernel::vm

#endif
