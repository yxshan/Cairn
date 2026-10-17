#include <kernel/dev/core_trace.hpp>

/**
 * @brief 结构化事件的纯核心：把"记录形状"和"环形缓冲的算术"钉成编译期真值。
 *
 * @resp    用 static_assert 证明事件记录是 16 字节、崩溃记录是 80 字节、字段偏移与
 *          宿主约定的一致，以及环绕下标与"有效条数"的边界行为。
 * @nonresp 不写任何内存、不碰设备、不读时间、不做格式化：写入口与出口在
 *          `src/dev/trace.cpp`（那一层有 MMIO，因而是效果层）。
 * @onfail  形状不对就编译不过 —— 这是本文件唯一能给出的失败方式，也是它存在的理由。
 *
 * @invariant 记录的字节形状是内核与宿主的接口：本文件的断言就是这条接口的锁。
 * @note 纯核心约束：不出现 volatile、内联汇编、分配，也不调用 arch:: 与 dev:: 的副作用函数。
 * @see S4.7
 * @see docs/v1/检查系统-L3L2.md
 */

namespace kernel::dev {

/* ---- 事件记录的字节形状：4 个 32 位字，偏移即线上顺序 ---- */
static_assert(sizeof(Trace_rec) == Trace_rec_size, "事件记录必须是 16 字节");
static_assert(sizeof(Trace_rec) == 4 * sizeof(lib::u32), "记录就是 4 个 32 位字，没有填充");
static_assert(__builtin_offsetof(Trace_rec, id) == 0, "id 必须在偏移 0");
static_assert(__builtin_offsetof(Trace_rec, a) == 4, "a 必须在偏移 4");
static_assert(__builtin_offsetof(Trace_rec, b) == 8, "b 必须在偏移 8");
static_assert(__builtin_offsetof(Trace_rec, ts_lo) == 12, "ts_lo 必须在偏移 12");

/* ---- 环形缓冲的容量：条数乘单条字节数必须等于公布的字节数 ---- */
static_assert(Trace_ring_recs == 512, "环形缓冲的条数（容量账见头文件注释）");
static_assert(Trace_ring_bytes == 512 * 16, "512 条 × 16 字节 = 8192 字节");
static_assert(Trace_ring_bytes == 8 * 1024, "缓冲大小正好 8 KiB");

/* ---- 崩溃记录的字节形状：宿主按偏移解码，所以逐个字段钉住 ---- */
static_assert(sizeof(Panic_rec) == Panic_rec_size, "崩溃记录必须是 80 字节");
static_assert(__builtin_offsetof(Panic_rec, magic) == 0);
static_assert(__builtin_offsetof(Panic_rec, version) == 4);
static_assert(__builtin_offsetof(Panic_rec, scause) == 8);
static_assert(__builtin_offsetof(Panic_rec, stval) == 16);
static_assert(__builtin_offsetof(Panic_rec, sepc) == 24);
static_assert(__builtin_offsetof(Panic_rec, sstatus) == 32);
static_assert(__builtin_offsetof(Panic_rec, satp) == 40);
static_assert(__builtin_offsetof(Panic_rec, pid) == 48);
static_assert(__builtin_offsetof(Panic_rec, tid) == 52);
static_assert(__builtin_offsetof(Panic_rec, hart) == 56);
static_assert(__builtin_offsetof(Panic_rec, trap_count) == 64);
static_assert(__builtin_offsetof(Panic_rec, trace_seq) == 72);

/* ---- 环绕下标：写满一圈回到 0，且首尾相接 ---- */
static_assert(trace_slot(0) == 0);
static_assert(trace_slot(Trace_ring_recs - 1) == Trace_ring_recs - 1);
static_assert(trace_slot(Trace_ring_recs) == 0, "第 N 条回到 0 号槽位");
static_assert(trace_slot(Trace_ring_recs + 3) == 3);

/* ---- 有效条数的三个边界：空、未绕圈、绕圈 ---- */
static_assert(trace_valid_count(0) == 0);
static_assert(trace_valid_count(1) == 1);
static_assert(trace_valid_count(Trace_ring_recs) == Trace_ring_recs);
static_assert(trace_valid_count(Trace_ring_recs + 7) == Trace_ring_recs, "绕圈后每个槽位都有效");
static_assert(trace_oldest_slot(0) == 0);
static_assert(trace_oldest_slot(Trace_ring_recs) == 0, "正好写满时最旧的一条在 0 号槽位");
static_assert(trace_oldest_slot(Trace_ring_recs + 1) == 1);

/* ---- 编码与哨兵：id 为 0 的记录就是空槽位，其余 ID 都不是 ---- */
static_assert(make_trace_rec(Trace_id::Boot, 7, 9, 11).id == 1);
static_assert(make_trace_rec(Trace_id::Boot, 7, 9, 11).a == 7);
static_assert(make_trace_rec(Trace_id::Boot, 7, 9, 11).b == 9);
static_assert(make_trace_rec(Trace_id::Boot, 7, 9, 11).ts_lo == 11);
static_assert(trace_rec_empty(Trace_rec{}), "全零记录就是空槽位");
static_assert(!trace_rec_empty(make_trace_rec(Trace_id::Panic, 0, 0, 0)));

/* ---- 崩溃记录的可信判定：魔数或版本被改一位就不合法 ---- */
static_assert(panic_rec_ok(Panic_rec{}), "默认构造的崩溃记录必须是合法的");
constexpr Panic_rec k_bad_magic{ 0, Trace_version };
static_assert(!panic_rec_ok(k_bad_magic), "魔数不对必须判为不合法");
constexpr Panic_rec k_bad_version{ Panic_magic, 99 };
static_assert(!panic_rec_ok(k_bad_version), "版本不对必须判为不合法");

} // namespace kernel::dev
