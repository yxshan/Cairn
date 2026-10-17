#ifndef KERNEL_DEV_TRACE_HPP
#define KERNEL_DEV_TRACE_HPP

/**
 * @brief dev：结构化事件通道的副作用外壳（静态环形缓冲 + virtio-serial 的 emerg_wr）。
 *
 * @resp    往静态环形缓冲里写 16 字节定长记录；把同一条记录用小端分帧镜像到
 *          virtio-serial 的 `emerg_wr`（一次 32 位 MMIO 写送一个字节，不需要队列）；
 *          在崩溃路径上落地 80 字节的 `panic_rec` 并先送一行 emerg 文本。
 * @nonresp 不做格式化（记录里没有字符串，名字映射在宿主侧）、不分配内存、
 *          不建 virtqueue、不写设备 status、不处理中断、不返回错误。
 * @onfail  写不出去就丢：`emerg_wr` 设备不在场时只写环形缓冲，一个字符也不发；
 *          本模块没有失败返回，也没有重试。
 *
 * @note 为什么崩溃路径只用 `emerg_wr` 而不碰队列：virtio 规范把 `emerg_wr` 的存在
 *       理由逐字写成"灾难性故障（例如 virtio ring 损坏）"，也就是说这个时刻
 *       队列本身不可信。规范同时要求设备"即使未配置也必须允许写 `emerg_wr`"，
 *       本模块因此不写 status、不协商特性、不建描述符。
 * @note 正常路径在阶段 1 也只用 `emerg_wr`：一条事件按小端写成 20 字节的一帧
 *       （4 字节分帧魔数加 16 字节记录），每字节一次 32 位写 —— `emerg_wr` 一次只送
 *       一个字符。队列出口留到阶段 2，本阶段不做。
 * @warning `emerg_wr` 的传输在规范里只是 SHOULD（"SHOULD transmit the lower byte"），
 *          不是 MUST；它的实现细节（例如写入值恰好为 0 时 QEMU 不发字节）因此
 *          不能当成契约。所以分帧流是尽力而为的旁路：宿主解码器逐帧校验魔数，
 *          权威证据仍是环形缓冲的宿主 dump。
 * @warning 宿主 dump 依赖两个 C 链接的符号名（`dsh_trace_ring`、`dsh_trace_seq`、
 *          `dsh_trace_panic`）：它们是宿主工具的接口，改名等于改协议。
 * @irq     写入口在关中断与陷入上下文里都可以调用：没有锁、没有分配、没有阻塞。
 * @see S4.7
 * @see docs/v1/检查系统-L3L2.md
 */

#include <kernel/dev/core_trace.hpp>
#include <kernel/lib/types.hpp>

namespace kernel::dev {
namespace trace {

/**
 * @brief 探测 virtio-serial 并记下 `emerg_wr` 的 MMIO 基址。
 * @return 找到 devid=3 的 virtio-mmio 槽位时返回 true；否则 false（此后镜像静默丢弃）。
 * @pre  MMIO 窗口已在页表里（引导期 `boot.S` 建好的那段映射）。
 * @post 成功之后 `event` 的镜像才开始有输出；环形缓冲两条路径都写。
 * @note 探测方式与块设备同源：8 个固定槽位，按 MagicValue / Version / DeviceID 过滤；
 *       只认 modern（version 2），因为 `emerg_wr` 的偏移是 1.0 规范的布局。
 */
[[nodiscard]] bool init() noexcept;

/**
 * @brief 写入一条事件：环形缓冲 + 一次 `emerg_wr` 镜像。
 * @param[in] id 事件 ID（编译期常量）。
 * @param[in] a  第一个参数。
 * @param[in] b  第二个参数。
 * @post 记录落在 `trace_slot(seq)`，`seq` 加一，镜像已送到设备（设备在场时）。
 * @warning 调用点必须在寄存器保存之后：本函数会读 `time` CSR 并做 5 次 MMIO 写，
 *          放在陷入入口的保存序列之前会改写还没存下来的寄存器。
 */
void event(Trace_id id, lib::u32 a, lib::u32 b) noexcept;

/**
 * @brief 已写事件数（也就是下一条要写的序号）。
 * @return 单调递增的计数；环形缓冲绕圈之后它继续增大。
 */
[[nodiscard]] lib::u64 seq() noexcept;

/** @brief `emerg_wr` 的出口是否可用（探测成功过）。 */
[[nodiscard]] bool emerg_ready() noexcept;

/**
 * @brief 崩溃路径：先落地 `panic_rec`，再送一行 emerg 文本。
 * @param[in] r 已经填好的崩溃记录（由组合根从 CSR 与进程状态组装）。
 * @post 记录原样落在静态变量里（宿主可用 pmemsave 取），环形缓冲多一条 `Panic` 事件，
 *       并已通过 `emerg_wr` 送出 "PANIC scause=0x… sepc=0x… seq=0x…" 一行。
 * @note 顺序不能反：宿主 dump 是"内核已经不能配合"时的唯一证据，先落地再输出。
 * @warning 本函数不调用 `lib` 的任何输出：崩溃路径的第一条输出必须走 emerg_wr，
 *          控制台的输出由 `lib::panic` 在本函数返回之后进行。
 */
void panic(Panic_rec const& r) noexcept;

} // namespace trace
} // namespace kernel::dev

#endif
