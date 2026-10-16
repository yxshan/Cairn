#include <kernel/dev/blk.hpp>

/**
 * @brief 块设备请求的纯核心：virtqueue 的布局算术与请求编码、超块校验。
 *
 * @resp    描述符表 / avail / used 三段区域的偏移与对齐、环绕下标算法、
 *          请求类型的编码（写是 OUT、读是 IN），以及超块（磁盘上的元数据头）
 *          的校验和判定。
 * @nonresp 不碰 MMIO 寄存器，不分配内存，不发起任何真正的 I/O ——
 *          这些是纯粹的数字，因此可以整层在编译期验证。
 * @onfail  不失败、不返回错误码：布局不合规由 static_assert 在编译期直接拦下；
 *          超块不合法由 super_valid 返回 false，由调用方决定是当作新盘还是报错。
 *
 * @invariant 三段区域必须互不重叠、各自满足对齐要求，且全部装得进一个 4 KiB 帧。
 * @note 纯核心约束：不出现 volatile、内联汇编、分配，也不调用 arch::。
 * @see ADR-0019
 */

namespace kernel::dev {

namespace {

/* 规范对三段区域的对齐要求 + 不得重叠。在编译期钉死。
 * 之所以连「装得进一个帧」也要查：这三个区域共用同一块 DMA 帧，
 * 越界的那一段会踩到别的设备的描述符，症状是随机的 I/O 错乱。 */
constexpr bool layout_ok() noexcept
{
    // 顺序不能换：先查各自的对齐，再查两两不重叠。
    if ((Desc_off % 16) != 0) { return false; }          // 描述符表 16 字节对齐
    if ((Avail_off % 2) != 0) { return false; }          // avail 2 字节对齐
    if ((Used_off_aligned % 4) != 0) { return false; }   // used 4 字节对齐

    // avail 必须落在描述符表之后；used 必须落在 avail 段（含其头部与旗标）之后。
    if (Avail_off < Desc_off + Vq_size * 16) { return false; }
    if (Used_off_aligned < Avail_off + 4 + Vq_size * 2 + 2) { return false; }
    /* 整块 DMA 内存是一个 4 KiB 帧，三段必须装得下 */
    if (Used_off_aligned + 4 + Vq_size * 8 + 2 > 4096) { return false; }
    return true;
}

} // namespace

/* 编译期证明：布局常量与编码的真值表。
 * 这些断言在宿主编译器上求值，因此布局一旦被改错，编译就通不过。 */

static_assert(layout_ok(), "virtqueue 三段区域的布局不满足规范");
static_assert(Desc_off == 0);
static_assert(Avail_off == 128, "8 个描述符 × 16 字节 = 128");
static_assert(Used_off == 150, "avail 段 128+4+16+2 = 150");
static_assert(Used_off_aligned == 152, "used 必须 4 字节对齐，故 150 落到 152");

/* avail ring 的下标环绕：第 Vq_size 个又回到第 0 个。
 * 环绕是协议要求的（设备只按 u16 计数），不是实现偷懒。 */
static_assert(avail_ring_off(0) == Avail_off + 4);
static_assert(avail_ring_off(Vq_size) == avail_ring_off(0));
static_assert(avail_ring_off(1) == Avail_off + 6);

/* used ring 每项 8 字节（id:u32 + len:u32） */
static_assert(used_ring_off(0) == Used_off_aligned + 4);
static_assert(used_ring_off(1) == Used_off_aligned + 12);
static_assert(used_ring_off(Vq_size) == used_ring_off(0));

/* 请求编码：写是 OUT、读是 IN。弄反了会把磁盘内容抹掉，
 * 所以这一条不是「顺手断言一下」，而是防止读写方向互换的那道闸门。 */
static_assert(make_req(true,  0).type == Blk_out);
static_assert(make_req(false, 0).type == Blk_in);
static_assert(make_req(true, 7).sector == 7);
static_assert(make_req(false, 0).reserved == 0);

/* 超块校验：内容对得上才合法 */
constexpr Superblock k_good{ Super_magic, Super_version, 3,
                             super_checksum(Superblock{ Super_magic, Super_version, 3, 0 }) };
static_assert(super_valid(k_good), "正确构造的超块应当通过校验");
/* 计数器被改一位就不合法 */
constexpr Superblock k_tampered{ Super_magic, Super_version, 4,
                                 super_checksum(Superblock{ Super_magic, Super_version, 3, 0 }) };
static_assert(!super_valid(k_tampered), "计数器被改过就必须报不合法");
/* 魔数不对也不合法 */
constexpr Superblock k_wrong_magic{ 0, Super_version, 3,
                                    super_checksum(Superblock{ Super_magic, Super_version, 3, 0 }) };
static_assert(!super_valid(k_wrong_magic), "魔数不对就必须报不合法");

} // namespace kernel::dev
