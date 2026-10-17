#ifndef KERNEL_DEV_CORE_TRACE_HPP
#define KERNEL_DEV_CORE_TRACE_HPP

/**
 * @brief dev：结构化事件的纯核心（记录形状、环形缓冲容量、环绕下标、崩溃记录布局）。
 *
 * @resp    定义 16 字节定长的事件记录、事件 ID 的编译期枚举、环形缓冲的容量与环绕
 *          下标算术、崩溃记录（panic_rec）的 80 字节定长布局，以及宿主解码要用的恒等式。
 * @nonresp 不写内存、不碰设备、不读时间、不做格式化、不返回错误：这里只有数字与形状，
 *          因此整层可以在宿主编译器上求值并由 static_assert 钉住。
 * @onfail  形状不对由 static_assert 在编译期拦下；运行期的纯函数不会失败。
 *
 * @invariant 事件记录恒为 16 字节（4 个 32 位字），没有长度字段、没有字符串、没有指针；
 *            崩溃记录恒为 80 字节，关键字段的偏移由断言钉住。这两个形状是内核与宿主
 *            之间的契约（宿主按固定步进解码），改它们等于改协议。
 *
 * @note 为什么记录里不放字符串：事件 ID 到名字的映射只放在宿主侧
 *       （`tools/trace_dump.py` 的名字表）。外部先例是 Zephyr 的字典式日志
 *       （静态字符串只放 ELF 里的引用，由线下解析器还原）与 Zircon 的字符串记录
 *       （字符串单独做驻留，记录头里只有长度与类型）。
 * @note 环形缓冲选静态数组而不是分配：内核全静态、无堆，且崩溃路径必须能写
 *       （分配器在崩溃时不可信）。
 * @see S4.7
 * @see docs/v1/检查系统-L3L2.md
 */

#include <kernel/lib/types.hpp>

namespace kernel::dev {

/**
 * @brief 事件 ID（编译期常量）。
 *
 * @note 宿主侧的名字表在 `tools/trace_dump.py` 的 `EVENT_NAMES`，与本枚举一一对应；
 *       内核里不存这些名字。新增事件必须先改这里，再同步宿主的表 ——
 *       两侧不一致时宿主会打出 `id=<数字>?`，而不是猜一个名字。
 */
enum class Trace_id : lib::u32 {
    None    = 0,   // 槽位从未被写过（宿主据此判断 .bss 初值）
    Boot    = 1,   // a = 阶段号，b = 0
    Switch  = 2,   // a = 目标进程 pid，b = 目标执行体编号
    Fault   = 3,   // a = scause，b = stval 的低 32 位（高位在 panic_rec 里）
    Panic   = 4,   // a = scause 的低 32 位，b = 崩溃时的 trace_seq 低 32 位
    Syscall = 5,   // 阶段 2 预留：a = 系统调用号，b = fd
    Timer   = 6,   // 阶段 2 预留：a = 时钟中断序号
};

/**
 * @brief 一条事件记录：16 字节定长。
 * @invariant 字段顺序就是线上顺序，每个字段 4 字节、总长 16 字节；偏移由
 *            `src/dev/core_trace.cpp` 的断言钉死，宿主按同样的偏移解码。
 * @note `ts_lo` 取 `time` CSR 的低 32 位：对齐成 4 个字之后，4 条记录正好是
 *       两条 32 字节 cache line，宿主一次读一大段再按 16 字节步进即可。
 */
struct Trace_rec {
    lib::u32 id;       // Trace_id 的数值；0 表示该槽位还没被写过
    lib::u32 a;        // 第一个参数（含义由 id 决定）
    lib::u32 b;        // 第二个参数（含义由 id 决定）
    lib::u32 ts_lo;    // 时间戳（time CSR 的低 32 位）
};

/** @brief 单条记录的字节数（宿主按它步进）。 */
inline constexpr lib::usize Trace_rec_size = 16;

//  容量账（这个数字与下面的推导必须是同一个来源，改一个就改另一个）：
//    每条记录 16 B；条数 512；总字节 512 × 16 = 8192 B = 8 KiB。
//  512 条这个起点来自可行性研究，它的含义在实测中被修正了：切换密集时事件速率
//  在每秒几千条的量级（实测数字参见 docs/v1/检查系统-L3L2.md 的容量账），所以
//  512 条只覆盖最近的一小段时间 —— 环是"崩溃时最近发生了什么"的窗口，不是
//  整段引导的日志。引导事件不靠环保留，而靠 emerg_wr 那条只追加的流由宿主落盘。
//  8 KiB 小于 trap 栈（8 KiB）与用户镜像的量级，.bss 的增量从既有余量里让出来。
//  事件频率与开销用真实事件测过；要不要加大环或按速率采样，留给下一阶段。
inline constexpr lib::usize Trace_ring_recs = 512;
inline constexpr lib::usize Trace_ring_bytes = Trace_ring_recs * Trace_rec_size;

//  本文件含 constexpr 函数定义，所以断言也留在这里一份：记录必须是 16 字节，
//  容量必须正好是条数乘单条字节数。src/dev/core_trace.cpp 里有逐字段的完整一套。
static_assert(sizeof(Trace_rec) == Trace_rec_size, "事件记录必须是 16 字节");
static_assert(Trace_ring_bytes == Trace_ring_recs * Trace_rec_size, "容量 = 条数 × 单条字节数");

/** @brief 正常路径出口的分帧魔数：宿主靠它把二进制记录与崩溃路径的 ASCII 行分开。 */
inline constexpr lib::u32 Trace_frame_magic = 0x5452'4143u;   // "TRAC" 的小端写法

/** @brief 崩溃记录（panic_rec）的魔数与版本。 */
inline constexpr lib::u32 Panic_magic = 0x5041'4E43u;         // "CNAP" 的小端写法
inline constexpr lib::u32 Trace_version = 1;

/**
 * @brief 崩溃时的定长记录：崩溃现场的全部结构化字段。
 *
 * @invariant 总长 80 字节，字段顺序与偏移由 `src/dev/core_trace.cpp` 的断言钉死；
 *            宿主用 QMP 按符号地址整块取出并按偏移解码。
 * @note 字段选得对是逐字参考 seL4 的 S 模式异常路径（先打 scause 与 stval 再停机），
 *       但 seL4 只有人看的那一份；本项目多留一份机器可读的。
 * @warning 这里的 CSR 字段是"崩溃那一刻硬件留在 CSR 里的值"，不是陷入帧里的副本：
 *          崩溃可能来自任何上下文，内核对它们的解释只对"刚刚陷入"成立。
 */
struct Panic_rec {
    lib::u32 magic = Panic_magic;
    lib::u32 version = Trace_version;
    lib::u64 scause = 0;
    lib::u64 stval = 0;
    lib::u64 sepc = 0;
    lib::u64 sstatus = 0;
    lib::u64 satp = 0;
    lib::u32 pid = 0;
    lib::u32 tid = 0;
    lib::u32 hart = 0;
    lib::u32 reserved0 = 0;   // 补齐到 8 字节边界，阅读者不要解释它
    lib::u64 trap_count = 0;
    lib::u64 trace_seq = 0;
};

/** @brief 崩溃记录的字节数（宿主按它 dump）。 */
inline constexpr lib::usize Panic_rec_size = 80;

/**
 * @brief 第 `seq` 条事件落在环的第几个槽位。
 * @param[in] seq 从 0 开始的事件序号。
 * @return 槽位下标（0 到 `Trace_ring_recs - 1`）。
 */
[[nodiscard]] constexpr lib::usize trace_slot(lib::u64 seq) noexcept
{
    return static_cast<lib::usize>(seq % Trace_ring_recs);
}

/**
 * @brief 把一条事件编码成记录。
 * @param[in] id    事件 ID。
 * @param[in] a     第一个参数。
 * @param[in] b     第二个参数。
 * @param[in] ts_lo 时间戳低 32 位。
 * @return 记录；字段顺序即线上顺序。
 */
[[nodiscard]] constexpr Trace_rec make_trace_rec(Trace_id id, lib::u32 a, lib::u32 b,
                                                 lib::u32 ts_lo) noexcept
{
    return Trace_rec{ static_cast<lib::u32>(id), a, b, ts_lo };
}

/**
 * @brief 槽位是否还是空的（从未被写过）。
 * @param[in] r 记录。
 * @return 记录 ID 为 0 时返回 true。
 * @note 用 0 当哨兵是因为事件 ID 从 1 开始；这也让宿主能区分
 *       "环形缓冲还没绕圈"与"这些槽位本来就是 .bss 的 0"。
 */
[[nodiscard]] constexpr bool trace_rec_empty(Trace_rec const& r) noexcept
{
    return r.id == 0;
}

/**
 * @brief 环里当前有效记录的条数。
 * @param[in] seq 已写事件数。
 * @return `min(seq, Trace_ring_recs)`：写满一圈之后每个槽位都有效。
 */
[[nodiscard]] constexpr lib::usize trace_valid_count(lib::u64 seq) noexcept
{
    return static_cast<lib::usize>(seq < Trace_ring_recs ? seq : Trace_ring_recs);
}

/**
 * @brief 最旧一条有效记录所在的槽位。
 * @param[in] seq 已写事件数。
 * @return 未绕圈时为 0；绕圈之后是下一次要写的槽位。
 */
[[nodiscard]] constexpr lib::usize trace_oldest_slot(lib::u64 seq) noexcept
{
    return seq <= Trace_ring_recs ? 0 : trace_slot(seq);
}

/**
 * @brief 崩溃记录是否可信（魔数与版本都对）。
 * @param[in] r 待查记录。
 * @return 两项都成立时返回 true。
 * @note 宿主侧对应同一条判定：只看魔数会把碰巧开头四个字节相同的随机数据当成有效记录。
 */
[[nodiscard]] constexpr bool panic_rec_ok(Panic_rec const& r) noexcept
{
    return r.magic == Panic_magic && r.version == Trace_version;
}

} // namespace kernel::dev

#endif
