# v1 设备与 I/O 子系统调研（`dev` + 中断的驱动侧）

> **性质**：调研 + 接口草案，不具效力；接口成为契约须走 S7.1 → S7.4。**范围**：`dev` 全部内容 + **中断的驱动侧**（PLIC、注册与分发、上半部/下半部取舍）。
> **边界**：**trap 入口、CSR（`sie`/`sip`/`scause`）、时钟、上下文切换归入口子系统（t6）**，本文只在边界处点明形状。日期：2026-10-12。
> **不复述标准原文，只引条款号。** 来源标签：**[V]** virtio v1.2 §号 · **[P]** RISC-V PLIC 规范 · **[U]** TI TL16C550C 数据手册 SLLS177I ·
> **[Q]** QEMU v11.0.0 `hw/riscv/virt.c`、`include/hw/riscv/virt.h`、`include/hw/virtio/virtio-blk.h`、`hw/virtio/virtio-mmio.c` · **[Qd]** QEMU 官方 virt 文档 ·
> **[S]** OpenSBI `docs/firmware/fw.md` · **[R]** RISC-V 特权规范 `src/priv/{supervisor,machine}.adoc` · **[M]** RISC-V RVWMO（`src/unpriv/rvwmo.adoc`）。URL 见 §1.4。

## 1. 待完成内容

### 1.1 范围内 / 范围外

| # | 内容 | 验收项 | 内外 |
|---|---|:--:|:--:|
| D1 | **早期控制台**：UART0 固定 MMIO 直写 + 最小初始化（LCR=8N1、关 FIFO/中断），供 `kprintf`/`panic` | V0、V1 | 内 |
| D2 | **16550 驱动**：分频器/FIFO/LCR 初始化，`tx_ready`/`tx_drained` 轮询，写完成刷出（panic 与 exit 前必须刷） | V0、V1、V8、V14 | 内 |
| D3 | **设备发现**：固定地址表 + 8 个 virtio-mmio 槽位的 MagicValue/Version/DeviceID 探测 | V12 | 内 |
| D4 | **PLIC 驱动 + 中断注册与分发**：priority/enable/threshold/claim/complete（S 模式上下文编号）；`arch` 钩子 → `dev` 分发；重复绑定与未注册中断的失败语义 | V5、V12 | 内 |
| D6 | **virtqueue 纯核心 + virtio-blk 初始化**：索引算术、三段区域布局、描述符链、blk 请求头与状态解码；§3.1 状态序列、特性协商、区域地址、QueueReady | V12（L1） | 内 |
| D8 | **请求生命周期**：轮询 used ring（有界 + `fence`）、超时、错误映射 | V12 | 内 |
| D9 | **DMA 能力化 + 对 `fs` 的块接口**：只收 `Cap<Frame>`、物理地址翻译、方向权利、单帧上限；扇区级 `read`/`write`/`flush`，`dev` 不认识文件 | V12、V3b | 内 |
| D11 | **设备能力的创建与引导接线**：经 `cap` 工厂创建，引导期交给 `init`/`fs` | V3、V3b、V8 | 内 |
| D12 | **控制台接进 fd 0/1/2**：`CharDevice` → `File` 包装 + `ioctl(TCGETS)` 决策（`fs`+入口协作） | V8、V14 | 内（协作） |
| D13 | **MMIO 映射约定**（`0x10000000`、`0x10001000+`、`0xc000000`）+ **运行脚本约束**（必须走 virtio-mmio 传输 `-device virtio-blk-device`，`virt` 默认 PCIe 主桥不使用） | V4、V5、V12、V14 | 内 |
| — | **不做**：完整 PCI/PCIe 枚举、热插拔、多队列 virtio（`VIRTIO_BLK_F_MQ`）、间接描述符、`EVENT_IDX` 优化、网络设备、图形/音频/USB（S1.3）；`devfs` 与设备节点路径（v1 只需 fd 0/1/2）；DMA 非一致性缓存维护（[Q] virtio-mmio 节点未声明 `dma-noncoherent`）；通用 `ioctl` 透传（D.1 要"取代 ioctl 的万能口子"） | — | 外 |

### 1.2 关键取舍（附理由）

1. **设备发现 = 固定地址 + 自描述探测，不用设备树解析。** ① S1.2 锁定 QEMU `-machine virt`，地址表在 QEMU 7→11 稳定（[Q] virt.c:92–109）；
   ② OpenSBI 确实把 DTB 地址放在 `a1`（[S]；Linux `Documentation/arch/riscv/boot.rst` 同），但**解析 FDT**（字节序、`reg`/`interrupts` cells、字符串表）是独立工作项，
   而它的第一处用途恰是控制台——控制台必须在 FDT 解析可用之前就能输出（循环依赖）；
   ③ virtio 规范自身给出"静态知名地址 + 占位设备（DeviceID=0）"模型（[V] §4.2.2 表 4.1），并**要求**驱动先读 `MagicValue`/`Version`/`DeviceID`、DeviceID=0 即中止（[V] §4.2.3.1.1）——探测是规范定义的机制。
   代价：地址硬编码。缓解：表集中在一个纯核心文件、逐行核对 `virt.c`（无法自动断言，见 P8），`a1` 由 `boot` 保存不用（§4-1）。
2. **v1 的 I/O = 同步轮询**。理由：① `dev` ✗ `sched`/`tcb`（S3.2/刻意收紧），驱动**无法**阻塞，"发起 I/O 后谁来睡"这件事没有合法答案；② V12 的判定是"重启后数据仍在"，不需要并发；③ 避免了"睡眠时不得持有自旋锁"（S4.6）与"中断上下文不得分配"（S4.3）的全部纠缠，行为确定、可测；④ S1.3 已排除性能优化。
   代价：忙等烧 CPU。缓解：有界重试 + `Err::Timeout`（**不是**无限循环，F6 的精神）。将来改法与必须动的地方见 §4-3。
3. **中断仍要做**，即使 I/O 靠轮询：V5 要求中断成立，且 `dev` 是 S3.2"`dev` ✗ `sched`"的落点。完成判定以 used ring 为准，`InterruptStatus` 只是提示（[V] §2.7.8、§4.2.3.4）。
4. **`Device` 不作为能力对象类型**：S3.7 的表是 v1 最小集（新增类型须走 S7.4）；R4 反对为对称而拆。`BlockDevice` 与 `CharDevice` **无继承关系**（F8），共性只在 `dev` 内部复用。
5. **控制台必须包成 `File`**（D12）：S5.4 规定 fd 是能力的整数别名，故**不允许**在 `syscall` 里特判 fd 0/1/2；`fs` ✓ `dev`，方向正确。

### 1.3 技术偏序（依 S6.4 前置列，非时间表）

`V0/V1(D1,D2,部分 D13) → V4(D13 全) → V5(D4,D5) → V8(D12 写路径) → V11(fs,只读 initramfs,不需块设备) → V12(D3,D6–D11,D14) → V14(D2 刷出 + D12 ioctl)`

### 1.4 一手来源（2026-10-12 访问）

[V] https://docs.oasis-open.org/virtio/virtio/v1.2/virtio-v1.2.html · [P] https://github.com/riscv/riscv-plic-spec （`riscv-plic.adoc`）·
[U] https://www.ti.com/lit/ds/symlink/tl16c550c.pdf （SLLS177I，2021-03 修订）· [Q] https://github.com/qemu/qemu/blob/v11.0.0/hw/riscv/virt.c ·
[Qd] https://www.qemu.org/docs/master/system/riscv/virt.html · [S] https://github.com/riscv-software-src/opensbi/blob/master/docs/firmware/fw.md · [R][M] https://github.com/riscv/riscv-isa-manual · 印证 [S]：https://github.com/torvalds/linux/blob/master/Documentation/arch/riscv/boot.rst

**未取得一手来源（如实记录，结论不依赖它们）**：① **NS16550A 原始手册**——`pc16550d.pdf`/`ns16550a.pdf` 均 404，改用 [U]（寄存器兼容后继型号，寄存器选择表/LSR 位/分频器公式一致）；② **QEMU 把 `-device virtio-blk-device` 分配到第几个 virtio-mmio 槽位的规则**——未确认，故改为"按 DeviceID 探测槽位"（P6）。

## 2. 对应接口（草案）

### 2.0 依赖方向与对象类型

依赖（S3.2）：`dev` ✓ `lib` `arch` `cap` `vm` `ipc`；**✗ `sched`**（刻意收紧）、✗ `tcb`、✗ `fs`、✗ `proc`、✗ `syscall`。
对象类型（S3.7.2）：`BlockDevice`(`Read` `Write`)、`CharDevice`(`Read` `Write`)；**不引入 `Device`**。两者在接口头中**只有前置声明**，定义在 `src/dev/`（S3.3）。与外壳共用的协议常量用 `inline constexpr` 集中放实现侧 `src/dev/*_defs.h`（避免每 TU 一份内部链接副本，也不触发 `-Wunused-const-variable`）。

### 2.1 纯核心 `src/dev/core_uart.cpp`（F1/F2/F13）

```cpp
namespace kernel::dev {
enum class Uart_reg : uint16_t { Data = 0, Ier = 1, Iir = 2, Fcr = 2, Lcr = 3,
                                 Mcr = 4, Lsr = 5, Msr = 6, Scr = 7, Dll = 0, Dlm = 1 };
inline constexpr uint8_t LcrDlab = 0x80U, Lcr8N1 = 0x03U;   // LCR bit7=DLAB [U §7.7.4]；bits[1:0]=11→8 位
inline constexpr uint8_t LsrThre = 0x20U;   // LSR bit5：THR 空         [U §7.7.10]
inline constexpr uint8_t LsrTemt = 0x40U;   // LSR bit6：THR 与 TSR 都空
constexpr uintptr_t reg_addr(uintptr_t base, Uart_reg r) noexcept {
    return base + static_cast<uintptr_t>(r);              // reg-shift = 0 [Q virt.c:1696]
}
constexpr bool tx_ready(uint8_t lsr) noexcept   { return (lsr & LsrThre) != 0U; }
constexpr bool tx_drained(uint8_t lsr) noexcept { return (lsr & LsrTemt) != 0U; }
constexpr uint16_t uart_divisor(uint32_t clock_hz, uint32_t baud) noexcept {   // [U §7.7.11 式(1)]
    return static_cast<uint16_t>(clock_hz / (baud * 16U));
}
static_assert(reg_addr(0x10000000UL, Uart_reg::Lsr) == 0x10000005UL);
static_assert(tx_ready(LsrThre) && !tx_ready(0x00U));
static_assert(tx_drained(LsrTemt) && !tx_drained(LsrThre));
static_assert(uart_divisor(3686400U, 115200U) == 2U && Lcr8N1 == 0x03U);
} // namespace kernel::dev
```

### 2.2 纯核心 `src/dev/core_virtio.cpp`

```cpp
namespace kernel::dev {
enum class Mmio_reg : uint32_t {                          // [V §4.2.2 表 4.1]
    MagicValue = 0x000, Version = 0x004, DeviceId = 0x008, VendorId = 0x00c,
    DeviceFeatures = 0x010, DeviceFeaturesSel = 0x014, DriverFeatures = 0x020, DriverFeaturesSel = 0x024,
    QueueSel = 0x030, QueueNumMax = 0x034, QueueNum = 0x038, QueueReady = 0x044, QueueNotify = 0x050,
    InterruptStatus = 0x060, InterruptAck = 0x064, Status = 0x070,
    QueueDescLow = 0x080, QueueDriverLow = 0x090, QueueDeviceLow = 0x0a0,   // *High 各 +4
};
inline constexpr uint32_t MmioMagic = 0x74726976U;              // "virt"
inline constexpr uint32_t MmioV2 = 2U, DevIdBlock = 2U;         // legacy=1；block id=2 [V §5.2.1]
inline constexpr uint8_t StAck = 1U, StDriver = 2U, StDriverOk = 4U, StFeaturesOk = 8U, StFailed = 128U;  // [V §2.1]
constexpr bool is_modern_mmio(uint32_t magic, uint32_t ver) noexcept { return magic == MmioMagic && ver == MmioV2; }
constexpr uint16_t ring_slot(uint16_t idx, uint16_t qsz) noexcept {   // [V §2.7.6、§2.7.8]
    return static_cast<uint16_t>(idx & static_cast<uint16_t>(qsz - 1U));   // qsz 恒为 2 的幂
}
constexpr bool used_advanced(uint16_t used_idx, uint16_t last_seen) noexcept { return used_idx != last_seen; }
constexpr uint32_t align_up(uint32_t v, uint32_t a) noexcept { return (v + a - 1U) / a * a; }
constexpr uint32_t desc_bytes (uint16_t q) noexcept { return 16U * q; }        // 三段区域与对齐 [V §2.7 表]
constexpr uint32_t avail_bytes(uint16_t q) noexcept { return 6U + 2U * q; }    // desc 16 / avail 2 / used 4
constexpr uint32_t used_bytes (uint16_t q) noexcept { return 6U + 8U * q; }
constexpr uint32_t used_off(uint16_t q) noexcept { return align_up(desc_bytes(q) + avail_bytes(q), 4U); }
constexpr uint32_t vq_bytes(uint16_t q) noexcept { return used_off(q) + used_bytes(q); }
constexpr bool vq_fits_frame(uint16_t q, uint32_t frame_bytes) noexcept {
    return q >= 2U && (q & static_cast<uint16_t>(q - 1U)) == 0U && vq_bytes(q) <= frame_bytes;
}
struct Desc { uint64_t addr; uint32_t len; uint16_t flags; uint16_t next; };     // [V §2.7.5]
static_assert(sizeof(Desc) == 16U);
inline constexpr uint16_t DescFNext = 1U, DescFWrite = 2U;
enum class Blk : uint32_t { In = 0U, Out = 1U, Flush = 4U };                    // [V §5.2.6]
enum class BlkResult : uint8_t { Ok = 0U, IoErr = 1U, Unsupp = 2U };
struct BlkHdr { uint32_t type; uint32_t reserved; uint64_t sector; };
static_assert(sizeof(BlkHdr) == 16U);                     // 小端；riscv64/QEMU 为 LE
constexpr BlkHdr blk_hdr(Blk t, uint64_t sector) noexcept {
    return BlkHdr{ static_cast<uint32_t>(t), 0U, sector };
}
constexpr bool sector_in_capacity(uint64_t sector, uint32_t nsec, uint64_t sectors) noexcept {
    return nsec != 0U && sector <= sectors && nsec <= sectors - sector;
}
static_assert(is_modern_mmio(0x74726976U, 2U) && !is_modern_mmio(0x74726976U, 1U));
static_assert(ring_slot(15U, 8U) == 7U && ring_slot(8U, 8U) == 0U && used_advanced(1U, 0U));
static_assert(desc_bytes(8U) == 128U && used_off(8U) == 152U && vq_bytes(8U) == 222U);
static_assert(vq_fits_frame(128U, 4096U) && !vq_fits_frame(256U, 4096U));      // 单帧可容 qsz ≤ 128
static_assert(blk_hdr(Blk::In, 8U).sector == 8U && sector_in_capacity(0U, 8U, 8U)
              && !sector_in_capacity(1U, 8U, 8U));
} // namespace kernel::dev
```

### 2.3 纯核心 `src/dev/core_plic.cpp`

```cpp
namespace kernel::dev {
inline constexpr uintptr_t PlicBase = 0xc000000UL;                                  // [Q virt.c:92]
inline constexpr uint32_t PlicEnableBase = 0x2000U, PlicEnableStride = 0x80U;        // [Q virt.h:115-123]
inline constexpr uint32_t PlicContextBase = 0x200000U, PlicContextStride = 0x1000U;
// S 模式上下文编号 = hartid*2+1（M = hartid*2）[P §Hart Contexts；Q virt.c:471-492 的配对]
constexpr uint32_t s_context(unsigned hart) noexcept { return hart * 2U + 1U; }
constexpr uint32_t enable_bit(uint32_t source) noexcept { return 1U << (source % 32U); }
constexpr uint32_t enable_off(unsigned hart, uint32_t source) noexcept {
    return PlicEnableBase + s_context(hart) * PlicEnableStride + (source / 32U) * 4U;
}
constexpr uint32_t threshold_off(unsigned hart) noexcept {
    return PlicContextBase + s_context(hart) * PlicContextStride;
}
constexpr uint32_t claim_off(unsigned hart) noexcept { return threshold_off(hart) + 4U; }
constexpr uint32_t priority_off(uint32_t source) noexcept { return source * 4U; }  // id 0 = "无中断"
static_assert(enable_off(0U, 10U) == 0x2080U && enable_bit(10U) == 0x400U);
static_assert(claim_off(0U) == 0x201004U && priority_off(1U) == 4U);
} // namespace kernel::dev
```

### 2.4 副作用外壳接口头 `include/kernel/dev/device.h`

```cpp
// 本模块负责：设备发现、驱动（16550 UART / virtio-blk）、PLIC 与中断注册分发、设备能力对象。
// 本模块不负责：trap 入口与 CSR（arch）、阻塞与调度（sched/tcb）、路径与文件语义（fs）。
// 失败归属：发现与 I/O 失败由 dev 返回 Result，调用者不得忽略（S4.5）。
namespace kernel::dev {
struct BlockDevice;                                       // 不透明：定义在 src/dev/（S3.3）
struct CharDevice;
enum class Irq : uint16_t {                               // [Q virt.h:97-101]
    Virtio0 = 1U, Virtio1 = 2U, Virtio2 = 3U, Virtio3 = 4U,
    Virtio4 = 5U, Virtio5 = 6U, Virtio6 = 7U, Virtio7 = 8U, Uart0 = 10U,
};
inline constexpr unsigned MmioSlots = 8U;
struct Mmio_slot { Irq irq; uint16_t index; uint32_t device_id; };
static_assert(sizeof(Mmio_slot) <= 8U);
// —— 发现与创建（引导期；未发现不算致命失败）——
Result<unsigned, Err> discover_virtio_mmio(Span<Mmio_slot> out) noexcept;   // 逐槽读魔数/版本/DeviceID
Result<Owned<Cap<CharDevice>>,  Err> create_uart0() noexcept;               // 0x10000000，IRQ 10
Result<Owned<Cap<BlockDevice>>, Err> create_virtio_blk(Mmio_slot const& slot,
                                                      Cap<Frame> const& vq_frame) noexcept;
// —— 字符设备（CharDevice：Read/Write）——
Result<size_t, Err> char_write(Cap<CharDevice> const& c, Span<uint8_t const> in) noexcept;  // 需 Write
Result<size_t, Err> char_read (Cap<CharDevice> const& c, Span<uint8_t> out) noexcept;       // 需 Read
Result<void,   Err> char_flush(Cap<CharDevice> const& c) noexcept;                           // 需 Write
// —— 块设备（BlockDevice：Read/Write）；单位恒为 512 字节扇区 [V §5.2.6] ——
inline constexpr uint32_t SectorSize = 512U;
Result<uint64_t, Err> blk_capacity(Cap<BlockDevice> const& b) noexcept;     // 查询，不需专属权利
Result<size_t,   Err> blk_read (Cap<BlockDevice> const& b, uint64_t lba, uint32_t nsec,
                                Cap<Frame> const& buf) noexcept;            // 需 Read + Frame::Write
Result<size_t,   Err> blk_write(Cap<BlockDevice> const& b, uint64_t lba, uint32_t nsec,
                                Cap<Frame> const& buf) noexcept;            // 需 Write + Frame::Read
Result<void,     Err> blk_flush(Cap<BlockDevice> const& b) noexcept;        // 需 Write（见 P4）
// —— 中断的驱动侧 ——
using Irq_handler = Result<void, Err> (*)(Irq) noexcept;                    // 无状态、无捕获（F7）
Result<void, Err> irq_attach(Irq irq, Irq_handler h) noexcept;              // 仅引导期；重复 → Err::Busy
Result<void, Err> irq_enable(Irq irq) noexcept;                             // 写 PLIC enable 位
Result<void, Err> init(Span<Mmio_slot const> slots) noexcept;               // 装配钩子 + 使能设备中断
Result<void, Err> on_external_irq() noexcept;          // 由 arch 钩子调用：claim → dispatch → complete
} // namespace kernel::dev
namespace kernel::arch {                                  // 归 t6；此处只列 dev 需要的形状
using External_irq_hook = void (*)() noexcept;
void set_external_irq_hook(External_irq_hook h) noexcept; // 引导期一次；F4 的"单一命名的所有者"
void irq_enable_supervisor_external() noexcept;           // sie.SEIE = bit 9 [R §sip/sie]
} // namespace kernel::arch
```

**为什么用回调而不是 `arch` 直接调 `dev`**：S3.2 是编译期引用规则（ADR-0004），表中 `arch` 只 ✓ `lib`、✗ `dev`，故方向只能是 `dev` ✓ `arch`：`dev` 引导期注册自己的处理函数。同一机制也是将来阻塞 I/O 所需的依赖反转（§4-3）。

### 2.5 外壳内部形状 `src/dev/`（不进接口头）

```cpp
namespace kernel::dev {
enum class Kind : uint8_t { Block, Char };
template <Kind K> struct Device_object {                 // 定义在此，不进接口头（S3.3）
    uintptr_t mmio; uint16_t irq; uint64_t capacity_sectors;
    static constexpr Kind kind = K;
};
struct CharDevice  : Device_object<Kind::Char>  {};       // 与接口头的前置声明同名同类
struct BlockDevice : Device_object<Kind::Block> {};       // 两个独立类型 → 权利掩码不混用（R1/R3）
constexpr unsigned IrqCount = 128U;                      // 模块可变状态的唯一命名所有者（F4 + S4.1 constinit）
struct Irq_bindings { Irq_handler slot[IrqCount]; };
constinit Irq_bindings g_bindings{};                     // 全 nullptr；只经下面两个接口访问
inline Result<void, Err> irq_attach(Irq irq, Irq_handler h) noexcept {
    auto const i = static_cast<unsigned>(irq);
    if (i >= IrqCount || h == nullptr) { return Err::Invalid; }
    if (g_bindings.slot[i] != nullptr) { return Err::Busy; }
    g_bindings.slot[i] = h;
    return {};
}
inline uint32_t mmio_read32(uintptr_t a) noexcept {       // MMIO 只在本目录与 src/arch/（F1 扫描项）
    return *reinterpret_cast<volatile uint32_t*>(a);
}
inline void mmio_write32(uintptr_t a, uint32_t v) noexcept {
    *reinterpret_cast<volatile uint32_t*>(a) = v;
}
inline void fence_iorw() noexcept { asm volatile("fence iorw, iorw" ::: "memory"); }
inline Result<void, Err> on_external_irq() noexcept {     // 有界循环（F6）；claim 必配 complete
    unsigned const hart = arch::hart_id();
    for (unsigned guard = 0U; guard < 64U; ++guard) {
        uint32_t const id = mmio_read32(PlicBase + claim_off(hart));
        if (id == 0U) { return {}; }
        Irq_handler const h = g_bindings.slot[id];
        if (h == nullptr) { mmio_write32(PlicBase + claim_off(hart), id); return Err::Unhandled; }
        Result<void, Err> const r = h(static_cast<Irq>(id));
        mmio_write32(PlicBase + claim_off(hart), id);     // 先 complete 再传播错误：否则该源永久静默
        if (!r) { return r; }
    }
    return Err::TooMany;                                  // 中断风暴：不静默忽略（S4.5）
}
} // namespace kernel::dev
```

### 2.6 DMA 缓冲区与能力（附录 D.1 的落点）

| 规则 | 形态 |
|---|---|
| 只接受能力 | 接口只收 `Cap<Frame>`；**禁止** `uint64_t phys_addr` 参数（设计参考 §5.3 反模式） |
| 物理地址翻译 | 唯一途径 `vm::frame_phys(Cap<Frame> const&) -> Phys_addr`（`vm` 是唯一知道帧物理地址的模块；`dev` ✓ `vm`） |
| 方向闸门 | `blk_read` 需 `Frame::Write`（设备写缓冲）；`blk_write` 需 `Frame::Read`；不足即 `Err::Permission`，**不降级、不内部再派生**（C3） |
| 物理连续 / 单帧上限 | 描述符引用的缓冲与三段区域必须物理连续（[V §2.7、§2.7.13.1]），`Cap<Frame>` 天然满足；v1 单次请求 ≤ 1 帧（4 KiB = 8 扇区），超出即 `Err::Invalid`，多帧散列见 §4-2 |
| 帧→内核虚拟地址 | **未定**：直映射常量偏移，还是显式 `vm::map_kernel(Cap<Frame>)`——取决于 `vm` 的地址空间设计（t1） |
| 队列内存 | 三段区域可共用一个 4 KiB 帧（qsz ≤ 128 时够，见 §2.2 断言）；也可分三帧（MMIO 允许分别写地址，[V §4.2.3.2]） |
| `Frame::Map` 与 DMA 无关 | 不以 `Map` 表达 DMA 权限（R2：两个权利若永远一起出现才是同一权利，这里不一起出现） |

### 2.7 未定项（附原因/归属）

U1 `Phys_addr` 是否新类型（建议是，避免与虚拟地址混用，F13）· U2 帧→内核虚拟地址途径（同 U1，t1）· U3 `sie.SEIE` 由 `dev::init` 还是入口 trap 初始化使能（t6；本文倾向入口统一使能，`dev` 只配 PLIC）· U4 `on_external_irq` 返回 `Err` 后由谁记账/panic（t6；不得静默，S4.5）
U5 `ioctl(TCGETS)` 返回 `ENOTTY` 还是伪造 `termios`（t6/t3；影响 V14 是否必须以非交互方式跑 busybox）· U6 控制台 `File` 包装的归属与形状（t3 `fs`）· U7 设备能力的引导分配点（t6 `init_caps`；`dev` 不依赖 `proc`/`boot`）· U8 是否新增 `Flush` 权利（须走 S7.4；v1 建议不新增，见 P4）

## 3. 完备性论证

### 3.1 对照 S5.3（承诺的 syscall 范围）

| syscall | 与 `dev` 的关系 |
|---|---|
| `read` `write` | `syscall` 查能力并衰减后转发：fd 指向 `File`（`fs`）；控制台 `File` 落到 `dev::char_read`/`char_write`，普通文件落到 `fs`（间接用 `dev::blk_*`） |
| `ioctl`（仅必要项） | v1 最小化（U5）；`dev` 不提供通用透传（D.1） |
| `lseek` `open` `openat` `close` `getdents64` `newfstatat` | 纯 `fs`（`dev` ✗ `fs`，不参与）；`mmap`/`munmap`/`brk` 归 `vm`，`dev` 只是 `Cap<Frame>` 消费者 |
| `clock_gettime` `nanosleep` | `arch`/入口（时钟归 t6）；其余 syscall 与 `dev` 无关 |

**结论**：S5.3 中与设备相关的只有 `read`/`write`/`ioctl`，且都经"fd = 能力别名"（S5.4）落在两个对象类型上，无遗漏、无越界。

### 3.2 对照 V0–V14（S6.4）

| # | `dev` 的贡献 | 判定 |
|---|---|---|
| V0 / V1 | D1 早期控制台是 V0 唯一输出通道；D2 是 `kprintf` 后端，`panic` 前需 `char_flush`（否则丢尾部输出） | 必需 |
| V2 / V4 | V2 归 `vm`；V4 需要 D13 的 MMIO 映射 | 前置 |
| V3 / V3b | 设备能力必须**经 `cap` 工厂**创建并记录来源槽位（S3.7.5：引导创建=无来源，衰减=源槽位），否则链断 | 协作 |
| V5 | D4/D5（tick 本身归 `arch`） | 必需 |
| V8 | D12 写路径：用户 `write(1)` → 控制台 `File` → `char_write` → UART | 必需 |
| V11 | 无（只读 initramfs 在内存） | 无 |
| V12 | D3、D6–D11、D14；"重启后数据仍在"要求写请求真的落盘 | 必需 |
| V14 | D2 刷出 + D12 ioctl 决策 + D14 运行脚本 | 必需 |
| V6 V7 V9 V10 V13 | 与 `dev` 无关 | 无 |

### 3.3 对照 S4.7 与第 4 章其余条款

F1：纯核心无 `volatile`/内联汇编/分配、不调外壳；MMIO 与 `fence` 只在 `src/dev/*.cpp` 与 `src/arch/`。F2：§2.1–§2.3 每个纯函数都有常量求值断言。
F3/F9/F10：描述符、请求头、槽位都是构造即冻结的值类型；无 setter、无 `T* out`、无跨模块裸指针。F4（+S4.1）：唯一可变所有者 `constinit g_bindings`，只经两个接口访问。
F5：全部外壳接口返回 `Result`；**发现失败不 `panic`**（没有磁盘也要能启动）。F6/F11：分发一层有界循环 + 提前返回，处理函数只做 ACK 与记账。
F7：对象类型的不透明实例即"能力接缝"；`Irq_handler` 是函数指针（无状态策略）。F8：两个设备类型无继承关系，`Device` 既不是基类也不是能力类型。
F12/F13：`char_write`/`blk_write`/`irq_enable` 等祈使式，`blk_capacity`/`tx_ready` 为查询；寄存器偏移、状态位、区域布局、PLIC 地址算术、请求头、容量判定全部 `constexpr`。
S4.3：中断上下文**不分配**；帧由调用者持有，谁分配谁释放。S4.6：中断侧不加会睡眠的锁，注册表引导期写、之后只读。
S3.3/S3.6：接口头只有前置声明，3 行注释齐全，无 `using namespace`；文件落在 `include/kernel/dev/`、`src/dev/`、`tests/hosted/dev/`。

### 3.4 与入口子系统的边界

**入口（t6）**：trap 入口、`scause` 判定（`0x…9` 外部中断 / `0x…5` 时钟，[R] 中断位为 1 时 1/5/9 分别对应 S 模式软件/时钟/外部中断）、`sie`/`sip` CSR、时钟、上下文保存恢复；提供 `arch::set_external_irq_hook` 与调用点。
**`dev`（本文）**：PLIC 全部 MMIO 操作、`Irq` 编号、注册表、分发、complete、每 IRQ 的处理函数。**未定**：`Err` 返回后的记账策略（U4）。

## 4. 可扩展性分析

| # | 项 | 判断 | 现在留什么 / 将来改哪里 |
|---|---|---|---|
| 1 | **设备树解析**（替代固定地址） | 该留扩展点 | 留：`boot` 保存 `a1`（[S]/[R]），地址表集中在纯核心，`discover_*` 签名不变。改：新增 `core_fdt.cpp`，把"扫固定槽位"换成"扫 DT 节点"，对外接口零改动 |
| 2 | **多帧/散列 I/O**（> 4 KiB） | 该留扩展点 | 留：描述符链已参数化（`Desc`+`next`），"单位=扇区、范围=帧内"写进接口注释。改：`blk_*` 的 `Cap<Frame>` 参数变 `Span<Cap<Frame> const>` 是**破坏性**改动，故现在就把契约写明 |
| 3 | **阻塞 I/O** | 该留扩展点（必须） | 留：`dev` 只承诺"发起 I/O 并返回 `Result`"，完成判定是 used ring 状态（数据而非信号）。改：`lib` 定义等待者抽象（`Waiter`：`wait()`/`notify()` 的函数指针或模板策略），`dev` 只调抽象；**唤醒实现**由持有线程的模块经 `tcb`/`sched` 提供，`dev` 永不 `#include` `sched`（S3.2）。这也是 §2.4 回调机制复用 |
| 4 | **下半部/延迟工作** | 该留扩展点，v1 不做机制 | 留：处理函数只做 ACK + 记账（F11、S4.3），把"完成事件"做成值（描述符 id + 状态）。改：`lib` 加无锁有界队列，处理函数 `push`、**入口/调度**在固定点 `drain`（drain 点不属于 `dev`） |
| 5 | **多队列 virtio（MQ）** | 过早设计（S1.3） | 留：队列已参数化（`qsz`、`ring_slot(idx,qsz)`）；QEMU 默认 `num-queues=1`，`VIRTIO_BLK_F_MQ` 仅多队列时暴露（[Q] `virtio-blk.c`）。改：加 `QueueSel` 循环与多 `Irq` 绑定，对象类型不变 |
| 6 | **PCI/PCIe 枚举与热插拔** | 过早设计 | 无。只把"必须用 `-device virtio-blk-device`"写进运行脚本（D14）。改：新增 `dev::pci` 与新的发现路径，`BlockDevice` 接口不变 |
| 7 | **驱动注册表 / 动态驱动** | 该留扩展点的一半 | 留：静态表 + 引导期 `irq_attach`/`create_*`；**不做** device model 层次结构（无 `Device` 基类、无总线抽象）。改：`create_*` 改为"按 DeviceID 查 `constexpr` 驱动表"（表项是函数指针） |
| 8 | **virtio-console 替代 16550** | 过早设计 | 无。改：新增一个 `CharDevice` 实现（DeviceID=3，[V §5.3]），接口不变 |

## 5. 与标准的符合性 + 发现的问题

### 5.1 符合性

| 判据 | 结论 |
|---|---|
| S3.1 / S3.2 | 符合；**不**依赖 `sched`（也不依赖 `tcb`）。中断侧用"`arch` 定义钩子 + `dev` 注册"反转，避免 `arch → dev`；阻塞 I/O 走 `lib` 等待者 |
| S3.4 / S3.7.2 | 符合：只有 `dev` 能经 `cap` 工厂创建两个设备类型的能力；衰减只允许取子集；跨类型派生必须经 `dev`。不新增权利/对象类型 |
| S5.4 | 符合的**前提**是 D12；不允许 `syscall` 特判 fd 0/1/2 |
| D.1 / D.3 | 符合（D.3 有措辞张力，见 P2）：只做接口预留 + `Cap<Frame>` 表达 DMA；策略留给引导分配（U7） |
| S1.3 / S6.1 / S6.2 | 符合：PCI/热插拔/多队列/网络全部点明为外且不假设其存在；§2.1–§2.3 全部可在宿主编译并 `static_assert`，不需要 QEMU |

### 5.2 发现的问题

- **P1（高，需 ADR）控制台归属重叠**：S3.1 把"控制台输出"给 `arch`、把"UART"给 `dev`；不裁决就会出现两条写 UART 的路径（两套初始化，迟早互相踩）。
  **建议**：`arch` 保留"最小早期控制台"（直接 MMIO 写 `0x10000000`，供 `dev` 起来前的 `kprintf`/`panic`），`dev` 拥有完整驱动与控制台 `CharDevice`，就绪后只保留**一个**初始化者（另一条转发）。影响 V0/V1。
- **P2（中，需澄清）D.3 与驱动内权利校验冲突**：D.3 说"其余任何地方不得出现授权判断"，但驱动必须校验 `Cap<Frame>` 是否 `permits(Write)`、设备能力是否 `permits(Read)`——这是**机制校验**而非策略。
  **建议**：把 D.3 限定为"授权**策略**（哪些操作需要哪些权利）只出现在两处"，机制校验由各模块自负。否则没有模块能守住自己的不变量。影响 `dev`/`fs`/`cap` 接口评审。
- **P3（中，需 ADR）S5.1/C4 与设计参考的 `Cap<T>` 不一致**：S5.1 要"衰减以类型转换表达、编译期确定结果权限集合"，S3.7.6 R1 写 `Cap<T, Generic, Specific>`（像模板参数），设计参考 §1.2 却是 `Cap<T>` + 运行期 `derive`。三者不能同时字面成立。
  **建议**：保留运行期掩码但把"请求的权利集合"限为编译期常量，并在 `core_rights.cpp` 用 `static_assert` 证明 `intersect` 的子集性；"权利作模板参数"记为将来可选强化。影响所有模块接口签名。
- **P4（中，未定）V12 持久化 vs `BlockDevice` 只有 `Read`/`Write`**：落盘要靠 `VIRTIO_BLK_F_FLUSH`（[V §5.2.3]），而 S3.7.2 没有 `Flush` 权利。
  **建议（v1）**：`blk_flush` 归 `Write`，`fs` 在需要落盘时显式调用；不新增权利（须走 S7.4，R2 也反对为对称而拆）。影响 V12 的可演示方式。
- **P5（中）单一全局 `Right` 枚举跨对象类型共用 bit**：设计参考 §1.1 的 `enum class Right` 是全局的，`Frame::Read` 与 `BlockDevice::Read` 同一位，`Rights{mask}` 是裸掩码。
  **建议**：查询只经 `Cap<T>::permits`（类型绑定），`Rights` 只允许 `only()`/`intersect()` 构造（C3 已在值层禁止放大），并在 `cap` 接口头写明"掩码不得跨类型解释"。
- **P6（高，运行脚本）virtio-mmio 槽位不可假定**：8 个槽位各有地址与 IRQ 1..8（[Q] virt.c:839–860、1685–1690），设备落到哪个槽位不由客户机决定。
  **要求**：必须按 DeviceID 探测（`discover_virtio_mmio`），IRQ 取该槽位 `index+1`，绝不硬编码槽位。影响 V12 可复现性。
- **P7（低，记录）QEMU UART 时钟自相矛盾**：设备树 `clock-frequency`=3686400（[Q] virt.c:963），`serial_mm_init` 实际 baudbase=399193（[Q] virt.c:1696–1698）。
  **结论**：v1 只取"能可靠收发"的分频器并在注释记录此矛盾，不把波特率当正确性依据（正确性由 V0/V1 串口匹配判定）。
- **P8（低）固定地址表无法自动核对**：与 QEMU 的一致性只能人工核对 + L2 冒烟（探测到 0 个设备要显式失败）。**建议**：在表旁写死 `virt.c`/`virt.h` 行号与 QEMU 版本作为证据锚点。
- **P9（低）`dev` ✓ `ipc` 格可能多余**（v1 的 `dev` 不需要通道）；**P10（低）两项"未找到一手来源"**：NS16550A 原始手册、QEMU 槽位分配规则——均不影响结论（前者由 [U] 覆盖寄存器语义，后者由 P6 的探测策略绕过）。
