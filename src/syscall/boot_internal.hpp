/**
 * @brief 引导自检的跨单元声明（内部头，不是对外接口）。
 *
 * `boot_seq.cpp` 拆成多个自检单元之后，编排处需要看到各项自检与共用助手的声明。
 * 这些符号只在本目录内使用，不构成内核对外契约。
 *
 * @resp    声明自检函数与三个共用助手。
 * @nonresp 不含任何定义。
 * @onfail  无（纯声明）。
 * @see ADR-0017
 */
#ifndef KERNEL_SYSCALL_BOOT_INTERNAL_HPP
#define KERNEL_SYSCALL_BOOT_INTERNAL_HPP

#include <kernel/lib/types.hpp>
#include <kernel/proc/proc.hpp>
#include <kernel/vm/addr.hpp>
#include <kernel/vm/phys.hpp>

namespace kernel::syscall {

//  与各实现单元里的 `using` 保持一致：声明处直接写裸类型名。
using lib::u64;
using lib::usize;
using vm::Phys_addr;

//  跑一个用户程序的结果。定义放在头里：`run_user_image` 的返回类型必须在
//  每个包含本头的单元里完整可见。
struct User_run {
    bool     ok        = false;
    lib::u64 exit_code = 0;
    lib::usize initial_slots = 0;
    lib::usize exit_slots = 0;
};

//  跑一个用户程序（`/init`、`/bin/echo` 这些路径）。实现在 `boot_selftest_proc.cpp`。
[[nodiscard]] User_run run_user_image(const char* path, const char* name,
    proc::Root_terminal terminal = proc::Root_terminal::Standard) noexcept;

[[nodiscard]] bool verify_waits() noexcept;
void install_effects() noexcept;
void print_hex(const char* label, u64 v) noexcept;
[[nodiscard]] bool verify_higher_half() noexcept;
[[nodiscard]] bool verify_pte_asm_agreement() noexcept;
[[nodiscard]] bool verify_vm_core() noexcept;
[[nodiscard]] bool verify_lib() noexcept;
[[nodiscard]] bool verify_elf_type() noexcept;
[[nodiscard]] constexpr usize reserved_frames_up_to(Phys_addr end) noexcept;
[[nodiscard]] bool verify_direct_map_full() noexcept;
[[nodiscard]] bool verify_blk() noexcept;
[[nodiscard]] bool verify_fs() noexcept;
[[nodiscard]] bool verify_user_mode() noexcept;
[[nodiscard]] bool verify_console_grant_lifecycle() noexcept;
[[nodiscard]] bool verify_foreground_lifecycle() noexcept;
[[nodiscard]] bool verify_clone_lifecycle() noexcept;
[[nodiscard]] bool verify_processes() noexcept;
[[nodiscard]] bool verify_restricted_launch() noexcept;
[[nodiscard]] bool verify_channel() noexcept;
void burn(lib::u64 hundred_us) noexcept;
void cooperative_a() noexcept;
void cooperative_b() noexcept;
void preemptive_a() noexcept;
void preemptive_b() noexcept;
[[nodiscard]] bool verify_sched() noexcept;
[[nodiscard]] bool verify_timer() noexcept;
[[nodiscard]] bool verify_vm_mapping() noexcept;
[[nodiscard]] bool verify_sstc() noexcept;
[[nodiscard]] bool verify_cap() noexcept;
[[nodiscard]] bool verify_phys() noexcept;

} // namespace kernel::syscall

#endif
