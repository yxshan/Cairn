#ifndef KERNEL_LIB_CONSOLE_HPP
#define KERNEL_LIB_CONSOLE_HPP

/**
 * @brief lib：格式化输出与 panic 的副作用外壳（参见 S4.7 F1）。
 *
 * @resp    持有输出与停机两个副作用函数指针（sink），并在此之上提供 `putc` /
 *          `puts` / `kprintf` 以及不返回的 `panic`。
 * @nonresp 不实现输出本身：往哪里写由 sink 决定，`lib` 不认识任何设备；
 *          也不解释"该不该停机"，只执行停机。
 * @onfail  没有失败返回：sink 未安装时输出静默丢弃；`panic` 不返回。
 *
 * @note 依赖方向的解法（这正是本文件存在的理由）：`kprintf` 与 `panic` 属于 `lib`，
 *       而"控制台输出"属于 `arch`；同时 `lib` 不依赖任何模块（参见 S3.2）。
 *       于是 `lib` 需要输出目标却不能依赖 `arch`。采用的既有条款是：
 *       模块的可变状态必须是单一命名的所有者、且只能经该模块接口访问（参见 S4.7 F4），
 *       并要求它标 `constinit`（参见 S4.1）。
 *       结果是 sink 由 `lib` 持有、由 `syscall` 在引导时安装；方向
 *       `syscall` 到 `lib`、`arch` 到 `lib`，都合法。
 * @note 已知边界：sink 安装之前，本文件的输出是静默的。引导蹦床不用这里
 *       （它有自己的汇编 panic 路径），所以实际不会走到。
 * @irq  sink 是被直接调用的：在中断上下文里调用本文件同样可以，但能不能输出
 *       取决于安装进来的 sink。
 * @warning 输出被截断在 sink 的粒度上：`kprintf` 逐字符调 sink，中途不会有"整行
 *          原子"的保证。
 */

#include <kernel/lib/core_span.hpp>
#include <kernel/lib/types.hpp>

namespace kernel::lib {

/**
 * @brief 安装输出 / 停机 sink。
 * @param[in] sink 目标函数指针。
 * @pre  由组合根（`syscall`）在引导最早期调用，只调用一次。
 * @post 此后 `putc`/`puts`/`kprintf` 走到新 sink。
 * @warning "只调用一次"不是靠检查保证的：重复安装会直接换掉旧的。
 */
void set_console_sink(void (*sink)(char)) noexcept;
void set_halt_sink(void (*sink)()) noexcept;

/**
 * @brief 安装崩溃路径的"机器可读" sink。
 * @param[in] sink 无参函数：落地 `panic_rec` 并走独立于控制台的出口。
 * @pre  由组合根（`syscall`）在引导最早期安装，只调用一次。
 * @post 此后每次 `panic` 都会在控制台输出之前调用它。
 * @note 为什么用 sink 而不是让 `lib` 直接调 `dev`：`lib` 不依赖任何模块
 *       （依赖方向见 S3.2，参见之），而崩溃记录要读 CSR、要碰 virtio-serial —— 那些是
 *       `arch` 与 `dev` 的职责。sink 与既有的 console / halt 两个 sink 是同一个模式。
 * @note 顺序是契约的一部分：崩溃路径先写机器读的那份（`panic_rec` + `emerg_wr`），
 *       再写人看的那份（控制台）。`tools/trace_check.py` 的 Q2 检查守这一条。
 * @warning sink 返回之后 `panic` 还会继续走控制台，所以 sink 不能接管停机；
 *          它跑在内核已经不正常的时刻，因此不得分配、不得依赖控制台可用。
 */
void set_panic_sink(void (*sink)()) noexcept;

/**
 * @brief 逐字符输出。
 * @param[in] c 要输出的字符。
 * @note sink 未安装则静默丢弃：不报错、不缓冲。
 */
void putc(char c) noexcept;

/**
 * @brief 输出以 NUL 结尾的字符串。
 * @param[in] s 字符串首地址；必须是 NUL 结尾的可读内存。
 */
void puts(const char* s) noexcept;

/**
 * @brief 格式化输出。
 * @param[in] fmt 格式串（NUL 结尾）。
 * @param[in] ... 与各转换对应的实参。
 * @note 支持的转换（v1 不支持宽度与精度修饰符，所以调用方必须传完整宽度的类型）：
 *       `%s` 取 `const char*`、`%d` 取 `long`（i64）、`%u` 取 `unsigned long`（u64）、
 *       `%x` 取 `unsigned long`、`%%` 打出 `%`。
 *       未知转换按字面输出（`%q` 就打出 `%q`），不 panic。
 * @warning 没有 `%p`，这是刻意的：把指针转成整数必须用 `reinterpret_cast`，
 *          而它被限死在 `src/arch/`（参见 ADR-0015 §1.5）；`tools/gates.py` 的 C4 检查会把它抓出来
 *          （第一次就是在这个函数的 `%p` 分支上抓到的）。打印地址一律写 `0x%x`
 *          并传 `lib::u64`。
 * @warning 参数类型必须与转换严格对应：本函数不做任何类型检查，
 *          传错类型在 ABI 层面就已经错了。
 */
void kprintf(const char* fmt, ...) noexcept;

/**
 * @brief 内部不变式被破坏时的终止路径（参见 S4.5）。不返回。
 * @param[in] msg 停机原因（NUL 结尾的字符串）。
 * @post 通过 halt sink 停机；sink 未安装时自旋等待。
 */
[[noreturn]] void panic(const char* msg) noexcept;

} // namespace kernel::lib

#endif
