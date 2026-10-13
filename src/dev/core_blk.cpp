#include <kernel/dev/blk.hpp>

/* dev 的纯核心：virtqueue 的**布局算术**与请求编码（F1）。
 * 这一层没有 MMIO、没有分配 —— 只有偏移与位运算，所以可以在编译期完全验证。*/

namespace kernel::dev {

namespace {

/* 规范对三段区域的对齐要求 + 不得重叠。**在编译期钉死**。 */
constexpr bool layout_ok() noexcept
{
    if ((Desc_off % 16) != 0) { return false; }          // 描述符表 16 字节对齐
    if ((Avail_off % 2) != 0) { return false; }          // avail 2 字节对齐
    if ((Used_off_aligned % 4) != 0) { return false; }   // used 4 字节对齐

    if (Avail_off < Desc_off + Vq_size * 16) { return false; }
    if (Used_off_aligned < Avail_off + 4 + Vq_size * 2 + 2) { return false; }
    /* 整块 DMA 内存是一个 4 KiB 帧，三段必须装得下 */
    if (Used_off_aligned + 4 + Vq_size * 8 + 2 > 4096) { return false; }
    return true;
}

} // namespace

/* ================= F2：纯粹性由 static_assert 证明 ================= */

static_assert(layout_ok(), "virtqueue 三段区域的布局不满足规范");
static_assert(Desc_off == 0);
static_assert(Avail_off == 128, "8 个描述符 × 16 字节 = 128");
static_assert(Used_off == 150, "avail 段 128+4+16+2 = 150");
static_assert(Used_off_aligned == 152, "used 必须 4 字节对齐 ⇒ 150 → 152");

/* avail ring 的下标**环绕**：第 Vq_size 个又回到第 0 个 */
static_assert(avail_ring_off(0) == Avail_off + 4);
static_assert(avail_ring_off(Vq_size) == avail_ring_off(0));
static_assert(avail_ring_off(1) == Avail_off + 6);

/* used ring 每项 8 字节（id:u32 + len:u32） */
static_assert(used_ring_off(0) == Used_off_aligned + 4);
static_assert(used_ring_off(1) == Used_off_aligned + 12);
static_assert(used_ring_off(Vq_size) == used_ring_off(0));

/* 请求编码：**写=OUT，读=IN**（弄反了会把磁盘内容抹掉） */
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
