/* L3 可行性探针核（一次性实验代码，不属于内核构建）
 *
 * 目的：在不改内核源码的前提下，回答四个问题：
 *   ① 这台机器上有没有第二个 16550 串口？（枚举 MMIO，读 DTB 之外的另一条证据）
 *   ② 0000:  virtio-mmio 的 8 个槽位里，guest 能不能看见 virtio-console（devid=3）？
 *   ③ virtio-console 的 emerg_wr（单寄存器写即可出字节，见 virtio 1.2 §5.3.5）
 *      在这套 QEMU 实现上是不是真的生效？
 *   ④ 走完整 virtqueue 的 port0 transmitq 能不能把字节送到宿主 chardev？
 *
 * 跑法见 docs/research/开发时检查系统-参考实现与可行性.md 的"实验二"。
 * 载入方式与内核相同：-bios default -kernel probe.bin，入口在 0x8020_0000，S 模式。
 */

typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned long u64;

/* ---- 输出：SBI legacy console putchar（EID=1），与内核同一条路 ---- */
static void sbi_putc(char c)
{
    register u64 a0 asm("a0") = (u64)(u8)c;
    register u64 a7 asm("a7") = 1;
    asm volatile("ecall" : "+r"(a0) : "r"(a7) : "memory");
}

static void puts_(const char* s)
{
    while (*s != '\0') { sbi_putc(*s++); }
}

static void puthex(u64 v)
{
    char b[19];
    int i = 18;
    b[18] = '\0';
    if (v == 0) { sbi_putc('0'); return; }
    while (v != 0 && i > 0) {
        const u64 d = v & 0xf;
        b[--i] = (char)(d < 10 ? ('0' + d) : ('a' + d - 10));
        v >>= 4;
    }
    puts_(&b[i]);
}

static void putdec(u64 v)
{
    char b[21];
    int i = 20;
    b[20] = '\0';
    if (v == 0) { sbi_putc('0'); return; }
    while (v != 0 && i > 0) { b[--i] = (char)('0' + (v % 10)); v /= 10; }
    puts_(&b[i]);
}

/* ---- MMIO ---- */
static inline u32 rd32(u64 a) { return *(volatile u32*)a; }
static inline void wr32(u64 a, u32 v) { *(volatile u32*)a = v; }
static inline void fence_(void) { asm volatile("fence" ::: "memory"); }

static const u64 Uart0 = 0x10000000UL;

/* ---- virtio-mmio（modern / version 2，寄存器表与内核 src/dev/virtio_blk.cpp 一致）---- */
static const u64 Slot0 = 0x10001000UL;
static const u64 Slot_stride = 0x1000;
static const u64 R_magic = 0x000, R_version = 0x004, R_device_id = 0x008;
static const u64 R_dev_feat = 0x010, R_dev_feat_sel = 0x014;
static const u64 R_drv_feat = 0x020, R_drv_feat_sel = 0x024;
static const u64 R_queue_sel = 0x030, R_queue_num_max = 0x034, R_queue_num = 0x038;
static const u64 R_queue_ready = 0x044, R_queue_notify = 0x050, R_status = 0x070;
static const u64 R_qdesc_lo = 0x080, R_qdesc_hi = 0x084;
static const u64 R_qavail_lo = 0x090, R_qavail_hi = 0x094;
static const u64 R_qused_lo = 0x0a0, R_qused_hi = 0x0a4;
static const u64 R_config = 0x100;
static const u32 Magic = 0x74726976u;   /* "virt" */
static const u32 Dev_console = 3;
static const u32 St_ack = 1, St_driver = 2, St_driver_ok = 4, St_features_ok = 8;

/* 每个队列一套：8 个描述符（16 B 一个）、avail（2+2*8+2）、used（2+8*8+2）。 */
static u8  desc0[128] __attribute__((aligned(16)));
static u8  desc1[128] __attribute__((aligned(16)));
static u8  avail0[64] __attribute__((aligned(4)));
static u8  avail1[64] __attribute__((aligned(4)));
static u8  used0[128]  __attribute__((aligned(4)));
static u8  used1[128]  __attribute__((aligned(4)));
static u8  rxbuf[64]   __attribute__((aligned(16)));
static u8  txbuf[64]   __attribute__((aligned(16)));
static volatile u32 g_console = 0;   /* 找到的 virtio-console 的 MMIO 基址 */

static void desc_set(u8* t, int i, u64 addr, u32 len, u16 flags, u16 next)
{
    u8* d = t + 16 * i;
    /* addr / len 按小端逐字节写，避免对齐与端序假设 */
    for (int k = 0; k < 8; ++k) { d[k] = (u8)(addr >> (8 * k)); }
    for (int k = 0; k < 4; ++k) { d[8 + k] = (u8)(len >> (8 * k)); }
    d[12] = (u8)flags; d[13] = (u8)(flags >> 8);
    d[14] = (u8)next;  d[15] = (u8)(next >> 8);
}

static void avail_add(u8* a, u16 desc_idx)
{
    u16 idx = (u16)(a[2] | (a[3] << 8));
    const u16 slot = (u16)(idx % 8);
    a[4 + 2 * slot] = (u8)desc_idx;
    a[5 + 2 * slot] = (u8)(desc_idx >> 8);
    fence_();
    idx = (u16)(idx + 1);
    a[2] = (u8)idx; a[3] = (u8)(idx >> 8);
}

/* used 环形队列由设备写：读它必须是 volatile，否则编译器会把这次读提出循环外，
 * 第一次跑就踩到了 —— 打印时 used.idx=1 但循环计数却跑满，说明轮询是假的。 */
static u16 used_idx(const volatile u8* u) { return (u16)(u[2] | (u[3] << 8)); }

static void setup_queue(u64 base, u32 qsel, u8* desc, u8* avail, u8* used)
{
    wr32(base + R_queue_sel, qsel);
    const u32 nummax = rd32(base + R_queue_num_max);
    puts_("  q"); putdec(qsel); puts_(" nummax="); putdec(nummax);
    wr32(base + R_queue_num, 8);
    wr32(base + R_qdesc_lo, (u32)(u64)desc);
    wr32(base + R_qdesc_hi, (u32)((u64)desc >> 32));
    wr32(base + R_qavail_lo, (u32)(u64)avail);
    wr32(base + R_qavail_hi, (u32)((u64)avail >> 32));
    wr32(base + R_qused_lo, (u32)(u64)used);
    wr32(base + R_qused_hi, (u32)((u64)used >> 32));
    wr32(base + R_queue_ready, 1);
    puts_(" ready="); putdec(rd32(base + R_queue_ready));
}

/* 装 stvec：本探针故意会去碰一个可能不存在的第二串口，
 * 必须有 trap 向量才能把"访存异常"变成可读的输出，而不是不明不白地重入 _start。 */
void probe_trap_c(unsigned long, unsigned long, unsigned long);

static void install_trap_vector(void)
{
    extern void probe_trap_vector(void);
    asm volatile("csrw stvec, %0" ::"r"((unsigned long)probe_trap_vector));
}

void probe_main(void)
{
    install_trap_vector();
    puts_("\n=== L3 PROBE START ===\n");

    /* ---- ① 串口：uart0 直读 LSR；再看 0x10001000 到底是什么 ---- */
    puts_("P1 uart0-lsr=0x"); puthex(rd32(Uart0 + 0)); puts_(" ");
    puts_("at-0x10001000-magic=0x"); puthex(rd32(Slot0 + R_magic));
    puts_(" ver="); putdec(rd32(Slot0 + R_version));
    puts_(" devid="); putdec(rd32(Slot0 + R_device_id));
    puts_("\n");

    /* ---- ② 枚举 8 个 virtio-mmio 槽位 ---- */
    for (u64 i = 0; i < 8; ++i) {
        const u64 b = Slot0 + i * Slot_stride;
        const u32 magic = rd32(b + R_magic);
        puts_("P2 slot"); putdec(i);
        puts_(" base=0x"); puthex(b);
        puts_(" magic=0x"); puthex(magic);
        puts_(" ver="); putdec(rd32(b + R_version));
        puts_(" devid="); putdec(rd32(b + R_device_id));
        /* 只有一个 16550 的话，这里不会有任何 "16550" 字样 */
        puts_("\n");
        if (magic == Magic && rd32(b + R_device_id) == Dev_console && g_console == 0) {
            g_console = (u32)b;
        }
    }

    if (g_console == 0) {
        puts_("P3 NO virtio-console (devid=3) present\n");
        puts_("=== L3 PROBE END ===\n");
        return;
    }
    const u64 base = (u64)g_console;
    puts_("P3 console-base=0x"); puthex(base); puts_("\n");

    /* ---- ③ 特性位与 config（不协商 MULTIPORT：port0 的队列 0/1 总是存在）---- */
    wr32(base + R_dev_feat_sel, 0);
    const u32 flo = rd32(base + R_dev_feat);
    wr32(base + R_dev_feat_sel, 1);
    const u32 fhi = rd32(base + R_dev_feat);
    puts_("P4 features lo=0x"); puthex(flo); puts_(" hi=0x"); puthex(fhi);
    puts_(" F_SIZE="); putdec(flo & 1);
    puts_(" F_MULTIPORT="); putdec((flo >> 1) & 1);
    puts_(" F_EMERG_WRITE="); putdec((flo >> 2) & 1);
    puts_("\n");

    const u32 cols = rd32(base + R_config + 0) & 0xffff;
    const u32 rows = rd32(base + R_config + 0) >> 16;
    const u32 maxports = rd32(base + R_config + 4);
    const u32 emerg = rd32(base + R_config + 8);
    puts_("P5 config cols="); putdec(cols); puts_(" rows="); putdec(rows);
    puts_(" max_nr_ports="); putdec(maxports); puts_(" emerg_wr="); putdec(emerg);
    puts_("\n");

    /* ---- ③b emerg_wr：特权级看，设备必须允许在未配置状态下写（§5.3.5.1）---- */
    wr32(base + R_config + 8, 'E');
    wr32(base + R_config + 8, 'M');
    wr32(base + R_config + 8, 'G');
    wr32(base + R_config + 8, '\n');
    puts_("P6 emerg-wrote-EMG\n");

    /* ---- ④ 完整的 modern 初始化 + port0 transmitq ---- */
    wr32(base + R_status, 0);
    wr32(base + R_status, rd32(base + R_status) | St_ack);
    wr32(base + R_status, rd32(base + R_status) | St_driver);
    /* 只接受 VIRTIO_F_VERSION_1（bit 32，落在 sel=1 的 bit0） */
    wr32(base + R_drv_feat_sel, 0);
    wr32(base + R_drv_feat, 0);
    wr32(base + R_drv_feat_sel, 1);
    wr32(base + R_drv_feat, 1);
    wr32(base + R_status, rd32(base + R_status) | St_features_ok);
    puts_("P7 status-after-features-ok=0x"); puthex(rd32(base + R_status));
    puts_(" features_ok_stuck="); putdec((rd32(base + R_status) & St_features_ok) != 0);
    puts_("\n");

    setup_queue(base, 0, desc0, avail0, used0);
    puts_("\n");
    setup_queue(base, 1, desc1, avail1, used1);
    puts_("\n");

    /* 按 §5.3.5：receiveq 要放至少一个空缓冲 */
    desc_set(desc0, 0, (u64)rxbuf, sizeof(rxbuf), 2 /*WRITE*/, 0);
    avail_add(avail0, 0);

    wr32(base + R_status, rd32(base + R_status) | St_driver_ok);
    puts_("P8 status-final=0x"); puthex(rd32(base + R_status)); puts_("\n");

    /* 发送：一个 device-readable 描述符 */
    const char* msg = "P9 virtio-serial port0 TX via virtqueue OK\n";
    u32 n = 0;
    while (msg[n] != '\0' && n < sizeof(txbuf)) { txbuf[n] = (u8)msg[n]; ++n; }
    desc_set(desc1, 0, (u64)txbuf, n, 0 /*device reads*/, 0);
    avail_add(avail1, 0);
    fence_();
    wr32(base + R_queue_notify, 1);

    u32 spins = 0;
    while (used_idx(used1) == 0 && spins < 20000000u) { ++spins; }
    puts_("P10 tx usedidx="); putdec(used_idx(used1));
    puts_(" spins="); putdec(spins);
    puts_(" recv-usedidx="); putdec(used_idx(used0));
    puts_("\n");
    puts_("=== L3 PROBE END ===\n");

#ifdef PROBE_UART1
    /* ---- ⑤ 最后再做：第二串口真的存在吗？----
     * 走到这里前面的证据都已经吐出去了。对 0x1000_a000 的字节读若发生
     * load access fault，trap 向量会打印 P11 并停机。 */
    const u64 Uart1 = 0x1000a000UL;
    puts_("P11 uart1-probe addr=0x"); puthex(Uart1);
    puts_(" lsr=0x"); puthex(*(volatile u8*)(Uart1 + 5));
    puts_(" (no fault)\n");
#endif
}

/* trap 向量的 C 入口：只打印不恢复（本探针不需要恢复）。 */
void probe_trap_c(unsigned long cause, unsigned long tval, unsigned long epc)
{
    puts_("\nP11 TRAP scause=0x"); puthex(cause);
    puts_(" stval=0x"); puthex(tval);
    puts_(" sepc=0x"); puthex(epc);
    puts_(" => second-uart-not-usable\n");
}
