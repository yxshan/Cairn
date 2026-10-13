# 离线权威常量与 QEMU virt 事实（关闭 A4 / A8 / A10）

> **性质**：**事实记录**（不具效力）。来源分级沿用 `docs/README.md`：`[本机实测]` ＞ `[原文]` ＞ `[转述]`。
> **依据**：`docs/M0-待实测与待定项.md` 的 **A4 / A8 / A10**。
> **本文件只记录事实与取得方式**，不改任何标准；据此做决定须走 S7.1 / S7.4。
> 日期：2026-10-12 · 环境：QEMU **11.0.0** + GNU Binutils **2.46.0**（`riscv64-elf-*`）+ 本机 `dtc`

---

## 0. 本次测量的方法（可复现，含一个必须知道的坑）

### 0.1 为什么不能只用 `-machine virt,dumpdtb`

`-machine virt,dumpdtb=dtb.bin` 导出的是 **QEMU 造出、尚未经 OpenSBI 修改** 的设备树。实测该 DTB **没有** `reserved-memory` 节点（§3 的 A10 就在那里）——所以**它取不到 OpenSBI 的占用区间**。

要拿到**内核实际收到**的设备树，必须让 Guest 自己把它交出来。本次用手写最小 S 模式荷载完成：

1. 荷载从 **`a1`**（OpenSBI 在 `a1` 传 FDT 物理地址；`a0` 是 hartid）取 FDT 指针；
2. 用大端读取头部的 `totalsize`（FDT 是**大端**格式；直接当 u64 读会得到 `0xedfe0dd0` 这种镜像值）；
3. 把 DTB 原样拷到 `0x81000000`，加 16 字节标记 `T9FDTCOPYBIN!!!` 与 4 字节大端长度；
4. 宿主用 **QEMU monitor 的 `pmemsave`** 把这段物理内存导出，再去掉标记交 `dtc`。

> **两个实测坑，后续照抄会踩**：
> **① `-monitor unix:<path>,server,nowait` 在本机 QEMU 11 上不建 socket**；`-monitor tcp:127.0.0.1:<port>,server,nowait` 可用。
> **② Guest 调 SBI `shutdown` 会直接让 QEMU 进程退出**，`pmemsave` 来不及执行；必须加 **`-no-shutdown`**，否则 monitor 连接会在 `pmemsave` 前被 reset。

### 0.2 三条命令（全部 `[本机实测]`）

```sh
# ① 造出"未经 OpenSBI 修改"的设备树
mkdir -p .tmp-t9 && cd .tmp-t9
qemu-system-riscv64 -machine virt,dumpdtb=dtb.bin -m 128M -nographic -bios default
dtc -I dtb -O dts dtb.bin            # → dtb.dts（§3.3 用它证明"无 reserved-memory"）

# ② 取出"内核实际收到"的设备树（自定义荷载 + monitor）
qemu-system-riscv64 -machine virt -m 128M -nographic -bios default \
    -kernel copy2.bin -no-shutdown \
    -monitor tcp:127.0.0.1:45455,server,nowait   # 荷载把 DTB 落在 0x81000000
# 另开连接后：pmemsave 0x81000000 16384 guest.ram
python3 -c "d=open('guest.ram','rb').read(); n=int.from_bytes(d[16:20],'big'); open('runtime.dtb','wb').write(d[32:32+n])"
dtc -I dtb -O dts runtime.dtb        # → runtime.dts（下面 §2/§3 的事实来源）

# ③ 实证 Sstc（§2.2）
qemu-system-riscv64 -machine virt -m 128M -nographic -bios default -kernel stime.bin
```

`runtime.dtb` 实测：`totalsize = 6084` 字节、`magic = 0xd00dfeed`。

---

## 1. A4：`DT_*` / `d_type` 的取值集合

### 1.1 来源一：本机 macOS SDK 头文件 `[原文]`

`/Library/Developer/CommandLineTools/SDKs/MacOSX14.sdk/usr/include/sys/dirent.h` 第 125–133 行：

```c
#define DT_UNKNOWN       0
#define DT_FIFO          1
#define DT_CHR           2
#define DT_DIR           4
#define DT_BLK           6
#define DT_REG           8
#define DT_LNK          10
#define DT_SOCK         12
#define DT_WHT          14
```

**这是本机可取得的、带完整 9 个常量的一手头文件**。但它是 **BSD/Darwin** 口径，与我们的 Linux ABI 目标**不完全同源**（见 §1.3）。

### 1.2 来源二：`libc` crate 0.2.155（`static.crates.io` 取得）`[原文]`

`libc-0.2.155/src/unix/mod.rs` 第 212–222 行定义**通用 unix 口径**（Linux 与 macOS 共用同一组值）：

```rust
pub const DT_UNKNOWN: u8 = 0;
pub const DT_FIFO:    u8 = 1;
pub const DT_CHR:     u8 = 2;
pub const DT_DIR:     u8 = 4;
pub const DT_BLK:     u8 = 6;
pub const DT_REG:     u8 = 8;
pub const DT_LNK:     u8 = 10;
pub const DT_SOCK:    u8 = 12;
```

**关键实测**：`grep -rn "DT_WHT" libc-0.2.155/src/unix/linux_like/` **无任何结果**；`DT_WHT` 只出现在 `libc-0.2.155/src/unix/hurd/mod.rs`（Hurd）。即——
**`libc` crate **不**为 Linux 提供 `DT_WHT`。** 且该 crate 的常量是 `u8`（与 Linux 的 `d_type` 类型一致）。

### 1.3 结论与两个口径的差异

| 常量 | 值 | Linux 口径存在？ | BSD/Darwin 口径 |
|---|---|---|---|
| `DT_UNKNOWN` | **0** | ✅ | ✅ |
| `DT_FIFO` | **1** | ✅ | ✅ |
| `DT_CHR` | **2** | ✅ | ✅ |
| `DT_DIR` | **4** | ✅ | ✅ |
| `DT_BLK` | **6** | ✅ | ✅ |
| `DT_REG` | **8** | ✅ | ✅ |
| `DT_LNK` | **10** | ✅ | ✅ |
| `DT_SOCK` | **12** | ✅ | ✅ |
| `DT_WHT` | **14** | **❌ Linux 无此常量**（仅 BSD/Darwin/Hurd） | ✅ |

**取值规律**（两个口径一致）：值 = `IFTODT(mode)` = `(mode & 0170000) >> 12`，即 S_IFMT 的高 4 位。所以 0/1/2/4/6/8/10/12 全部是**偶数**，中间奇数位从未被分配。

**对 v1 的处置建议**：

- **`d_type` 就是 `uf8`**，取值只可能是上表的 8 个（Linux 口径）。
- `DT_WHT` 在 Linux ABI 下**无法由 `getdents64` 返回**。v1 若要在值表里保留它，**必须标注"Linux 口径下不可达"**，否则会写出一条无法覆盖的分支（违反 S6.2 的确定性要求）。
- **`DT_UNKNOWN` 必须被 `fs` 显式处理**：Linux 允许文件系统返回 `DT_UNKNOWN`，此时用户态必须回退到 `fstatat`。initramfs 的 `fs` **应当总返回真实类型**，不返回 `DT_UNKNOWN`——这是本项目的实现选择，登记在此。

### 1.4 建议的 `static_assert` 写法（供写进 `include/`）

```cpp
// include/kernel/abi/dirent.h —— 纯值表，F13：取值在编译期钉死
namespace kernel::abi {
using lib::u8;
enum class D_type : u8 {                       // Linux/riscv64 口径（§1.3）
    Unknown = 0, Fifo = 1, Chr = 2, Dir = 4,
    Blk     = 6, Reg  = 8, Lnk = 10, Sock = 12,
};
// 值 = (mode & S_IFMT) >> 12 —— 与 IFTODT 一致（来源一 §1.1 的宏）
constexpr D_type iftodt(u32 mode) noexcept { return D_type((mode & 0170000U) >> 12); }
constexpr u32   dttoif(D_type t) noexcept { return u32(t) << 12; }
} // namespace kernel::abi

// —— 编译期钉死（F2/F13）：每条都必须在常量表达式中成立 ——
//     注意 u8 必须在 lib:: 下限定（static_assert 在命名空间外）
using kernel::lib::u8;
static_assert(u8(kernel::abi::D_type::Unknown) == 0u);
static_assert(u8(kernel::abi::D_type::Fifo)    == 1u);
static_assert(u8(kernel::abi::D_type::Chr)     == 2u);
static_assert(u8(kernel::abi::D_type::Dir)     == 4u);
static_assert(u8(kernel::abi::D_type::Blk)     == 6u);
static_assert(u8(kernel::abi::D_type::Reg)     == 8u);
static_assert(u8(kernel::abi::D_type::Lnk)     == 10u);
static_assert(u8(kernel::abi::D_type::Sock)    == 12u);
// 往返：iftodt ∘ dttoif 是恒等（仅在本表覆盖的 8 个值上）
static_assert(kernel::abi::iftodt(kernel::abi::dttoif(kernel::abi::D_type::Reg))
              == kernel::abi::D_type::Reg);
// v1 只把这些类型交给 getdents64；DT_WHT(14) 在 Linux 口径下不可达，故**不列入枚举**
```

> **`DT_*` 的一手来源状态**：**已取得**（§1.1 本机 SDK 头文件 + §1.2 `libc` crate）。
> **`getdents64` 的 `struct linux_dirent64` 字段布局（`d_ino`/`d_off`/`d_reclen`/`d_type`/`d_name`）**：本轮**未**从 musl/glibc 头文件取得一手来源（本机无 musl 头文件，`libc` crate 的 `dirent64` 也未在本轮逐字核对）。**标"未找到一手来源"**，A4 的关闭**只覆盖 `DT_*` 取值**，不覆盖该结构体的字段顺序与对齐——后者须另行取源。

---

## 2. A8：QEMU virt 是否提供 Sstc

### 2.1 设备树证据（`[本机实测]`，`runtime.dts`）

- `cpu@0` 的 **`riscv,isa-extensions`** 与 **`riscv,isa`** 两个属性里**都含 `sstc`**（各出现 1 次，全文共 2 次）：
  ```
  riscv,isa-extensions = "i","m","a","f","d","c","h","zic64b",...,"ssccptr","sscounterenw","ssstrict",
                         "sstc","sstvala","sstvecd","ssu64xl","svadu","svvptc";
  riscv,isa = "rv64imafdch_..._ssstrict_sstc_sstvala_..._svvptc";
  ```
- **设备树里没有任何 `stimecmp` 节点**（`grep -i stimecmp runtime.dts` 无结果）。
  **这不矛盾**：`stimecmp` 是 **CSR 指令接口**，不是设备树的节点——**设备树只通过 `sstc` 扩展位声明它存在**。指望在 DT 里找到 `stimecmp` 节点是**找错了地方**。

### 2.2 实证：S 模式确实能读写 `stimecmp`（`[本机实测]`）

设备树只说 QEMU 的 CPU 模型**声称**支持；真正决定 S 模式能不能用 `stimecmp` 的是 **`menvcfg.STCE`**（由 M 态固件置位）。所以做了一次直接试探：在 S 模式用 `csrw 0x14D`（`stimecmp`）写入 `0x1234567890ABCDEF`，再 `csrr` 读回。

```
T9-SSTC stimecmp_before=0x0000000000000000
T9-SSTC wrote=0x1234567890abcdef read_back=0x1234567890abcdef  MATCH=YES
```

**结论：写-读回完全一致 ⇒ `stimecmp` 在 S 模式可用、`menvcfg.STCE` 已被 OpenSBI 打开。**
（同一次测量里 `csrr 0x30A`（`menvcfg`）读到**空**——该 CSR 在 S 模式**确实不可读**，这**正常**：`menvcfg` 是 M 态 CSR，S 态只能读同名的 `menvcfg` 影子无此语义。**S 态不需要读它**，因为 §2.2 已直接证明 `STCE` 生效。不把这条当异常。）

> **旁证（`[转述]`，来自队长本轮 `make run` 的 OpenSBI v1.7 启动横幅）**：
> `Boot HART ISA Extensions : sstc,zicntr,zihpm,zicboz,zicbom,sdtrig,svadu`
> `Boot HART Base ISA : rv64imafdch`
> 这是**该 hart 实际生效**的扩展列表，与 §2.1 的设备树一致。**独立来源，互不依赖**。

### 2.3 给定时钟中断走哪条路（任务要求的明确结论）

**结论：`stimecmp` 可直接用；`sbi_set_timer` 只作为回退。**

| 方案 | 依据 | 评价 |
|---|---|---|
| **直接用 `stimecmp`**（写 CSR `0x14D`） | §2.1 设备树声明 + §2.2 本机实证写读成功 | **采用。** 少一次 `ecall`（SBI 调用有 ecall 开销与 M 态往返），且 `stimecmp` 是 `sstc` 提供的标准 S 态接口 |
| `sbi_set_timer`（SBI TIME 扩展） | OpenSBI 始终提供 | **仅作回退**：若将来换固件/QEMU 而 `sstc` 消失，它仍可用。**v1 不需要这条代码路径**（S1.3：v1 只跑 QEMU virt） |

**必须一并记录的语义差异**（决定实现细节，来源：RISC-V 特权规范 v1.13，与 `evidence/` 一致）：
- `stimecmp` 的匹配值**已经包含在 `time` 的同一时基**，无需再减 `time`；而 `sbi_set_timer` 的约定是传**绝对时刻**。两者都按"绝对时刻"用，但 `stimecmp` **不会**被 SBI 层做任何再解释。
- STIP 的置位是"**最终会**反映，但不保证立即"——**实现必须容忍偶发的伪时钟中断**（`stimecmp` 已推进但 STIP 尚未落下）。这条直接影响 `arch` 的定时器中断处理写法，登记在此。

### 2.4 `timebase-frequency`（`[本机实测]`）

`runtime.dts` 的 `cpus` 节点：**`timebase-frequency = <0x989680>` = `10 000 000` Hz = 10 MHz**。
（`dumpdtb` 的 DTB 给出**同一值**，两次一致。）

**用途**：`time` CSR 是 10 MHz 计数器 ⇒ 一个 tick = 100 ns；换算成墙钟时间用 `ticks * 100 / 1e9` 秒，纯整数运算即可（**不需要** 64 位除法以外的任何东西，且 10^7 与 10^9 的最简比是 1:100）。

### 2.5 `clock-frequency` 与 `04-dev` P7 的矛盾（任务特别要求核实）

**实测值（`[本机实测]`，`runtime.dtb` 原始字节）**：`serial@10000000` 节点的 `clock-frequency` 属性，属性名偏移 `0x1d0`、长度 `4`，原始字节：

```
00 38 40 00        →  大端 u32 = 0x00384000 = 3 686 400
```

**所以：设备树里确实是 `3686400`。**

⚠️ **一个会误导人的坑（本次实测发现）**：`dtc -I dtb -O dts` 会把这个属性**当成字符串**渲染，输出成
`clock-frequency = "", "8@";` —— 看着像空串加垃圾，**实际上 `0x00384000` 被当作 4 个 ASCII 字符打印了**（`0x00`、`'8'`、`'@'`、`0x00`）。
**判断这个属性必须看原始字节，不能看 `dtc` 的默认渲染。**

**对 P7 的处置**：`04-dev` P7 记录"设备树 `3686400` vs QEMU 源码 `399193`"，**前者本轮独立复核为真**。后者的 QEMU 源码行号本轮**未复核**（网络受限，未取到 `virt.c`），故**标 `[转述]`，本轮不改其结论**。

**结论**：P7 的矛盾**成立且已复核一半**（DT 侧）。处置不变：**v1 只取"能可靠收发"的分频器，不把波特率当正确性依据**；正确性仍由 V0/V1 的串口匹配判定。

---

## 3. A10：OpenSBI 占用的字节数

### 3.1 关键前提：这个区间**只在运行时设备树里**

`[本机实测]`：`-machine virt,dumpdtb=dtb.bin` 产出的 `dtb.dts` **没有 `reserved-memory` 节点**（`grep -c reserved-memory dtb.dts` = 0）。
**`reserved-memory` 是 OpenSBI 在启动时插进去的**，因此**只能从运行时设备树读**（方法见 §0.1）——这与 `01-vm` §1.0 引用的 OpenSBI `fdt_reserved_memory_fixup()` 的行为完全一致，且本轮**给出了端到端实测**。

### 3.2 实测结果（`[本机实测]`，`runtime.dts` 第 9–23 行）

```dts
reserved-memory {
    #address-cells = <0x02>;
    #size-cells = <0x02>;
    ranges;

    mmode_resv1@80000000 {
        reg = <0x00 0x80000000 0x00 0x40000>;   /* 0x8000_0000, 256 KiB */
        no-map;
    };

    mmode_resv0@80040000 {
        reg = <0x00 0x80040000 0x00 0x10000>;   /* 0x8004_0000, 64 KiB */
        no-map;
    };
};
```

| 节点 | 起始（物理） | 大小 | 结束（不含） |
|---|---|---|---|
| `mmode_resv1@80000000` | `0x8000_0000` | `0x4_0000` = **262 144 B = 256 KiB** | `0x8004_0000` |
| `mmode_resv0@80040000` | `0x8004_0000` | `0x1_0000` = **65 536 B = 64 KiB** | `0x8005_0000` |
| **合计** | **`0x8000_0000`** | **`0x5_0000` = 327 680 B = 320 KiB** | **`0x8005_0000`** |

**两个节点首尾相接、共 2 个、都是 `no-map`** ⇒ 实际占用是**一段连续的 `[0x8000_0000, 0x8005_0000)`，共 320 KiB**。

> **对 `01-vm` §1.3 的意义（这条最重要）**：`01-vm` 当时只能写"OpenSBI 占用的字节数**未找到一手来源**"并给"保守预留 + 运行时设备树修正"两条路。**现在有了确定值**：在 **QEMU 11.0.0 + OpenSBI v1.7 + `-m 128M`** 下是 **320 KiB（`0x50000`）**。
> **但 320 KiB 不是可以硬编码的常量**——它随 OpenSBI 版本与配置变化（OpenSBI 自己也是**动态**插这个节点的）。正确用法仍是：**运行时读 `/reserved-memory`**。硬编码值只能用作"boot 早期页帧分配器还没起来时"的**保守上界**，且必须留出余量。

### 3.3 RAM 基址与大小（独立确认）

`[本机实测]`，`runtime.dts` 第 47–50 行 **与** `dumpdtb` 的 `dtb.dts` 第 31–34 行，**两次给出完全相同的结果**：

```dts
memory@80000000 {
    device_type = "memory";
    reg = <0x00 0x80000000 0x00 0x8000000>;
};
```

| 项 | 值 |
|---|---|
| **RAM 基址** | **`0x8000_0000`** |
| **RAM 大小** | `0x800_0000` = 134 217 728 B = **128 MiB**（与 `-m 128M` 一致） |
| RAM 结束（不含） | `0x8800_0000` |

**与 `01-vm` §1.0 / §1.3 的对应**：`01-vm` 报的 `0x8000_0000` / 128 MiB **得到独立确认（两次、两条路径）**。
**可分配给页帧分配器的 RAM** = `[0x8005_0000, 0x8800_0000)`（扣掉 §3.2 的 320 KiB 固件区）**再扣掉内核镜像与引导期结构**；`01-vm` 页码换算（128 MiB ÷ 4 KiB = 32768 帧）**不受影响**。

---

## 4. 附带事实（M0 骨架要用）

### 4.1 `mmu-type` 的实际取值与"QEMU 说 sv57、项目用 Sv39"的差异

`[本机实测]`：`runtime.dts` 第 69 行 **`mmu-type = "riscv,sv57";`**（`dumpdtb` 的 DTB 同样）。

**这个差异必须写清楚，否则会误判成"配置错了"**：

- `mmu-type` 是 **CPU/平台的能力声明**：**这个 hart 的硬件支持 Sv57**。它**不是**"内核必须用 Sv57"，也**不是**"必须用 Sv57 才能启动"。
- Sv57 与 Sv39 的关系是**包含**，不是**冲突**：规范规定 `[#norm:Sv57_requires_Sv48]`、`[#norm:Sv48_requires_Sv39]` ⇒ **支持 Sv57 必然支持 Sv48，支持 Sv48 必然支持 Sv39**。所以"平台报 sv57" **恰恰保证**了 Sv39 可用。
- 用哪个由 **`satp.MODE`** 决定（Sv39 = `8`），是**内核的自由**。v1 选 Sv39（`01-vm` §1.5；`ADR-0011` 的 higher-half 布局基于 Sv39 的 39 位二分）。
- **本项目"用 Sv39"不违反任何东西**；`mmu-type` 的 `sv57` 只是"上限更高"。**不需要**为此改 `mmu-type` 或做任何兼容处理。
- **将来若要换 Sv48/Sv57**，平台**已经支持**（省去了"先确认硬件能力"这一步）——这是这条事实的正面价值。

### 4.2 全部 MMIO 设备基址（`[本机实测]`，`runtime.dts`）

| 节点 | 物理基址 | 长度 | `interrupts` | `compatible` |
|---|---|---|---|---|
| `test@100000` | `0x0010_0000` | `0x1000` | — | `sifive,test1` / `sifive,test0` / `syscon` |
| `rtc@101000` | `0x0010_1000` | `0x1000` | `0x0b` = 11 | `google,goldfish-rtc` |
| `clint@2000000` | `0x0200_0000` | `0x1_0000` | `interrupts-extended` | `sifive,clint0` |
| `plic@c000000` | `0x0C00_0000` | `0x60_0000` | — | `sifive,plic-1.0.0` |
| `serial@10000000` | `0x1000_0000` | `0x100` | `0x0a` = 10 | `ns16550a` |
| `virtio_mmio@10001000` | `0x1000_1000` | `0x1000` | `0x01` = 1 | `virtio,mmio` |
| `virtio_mmio@10002000` | `0x1000_2000` | `0x1000` | `0x02` = 2 | `virtio,mmio` |
| `virtio_mmio@10003000` | `0x1000_3000` | `0x1000` | `0x03` = 3 | `virtio,mmio` |
| `virtio_mmio@10004000` | `0x1000_4000` | `0x1000` | `0x04` = 4 | `virtio,mmio` |
| `virtio_mmio@10005000` | `0x1000_5000` | `0x1000` | `0x05` = 5 | `virtio,mmio` |
| `virtio_mmio@10006000` | `0x1000_6000` | `0x1000` | `0x06` = 6 | `virtio,mmio` |
| `virtio_mmio@10007000` | `0x1000_7000` | `0x1000` | `0x07` = 7 | `virtio,mmio` |
| `virtio_mmio@10008000` | `0x1000_8000` | `0x1000` | `0x08` = 8 | `virtio,mmio` |
| `fw-cfg@10100000` | `0x1010_0000` | `0x18` | — | `qemu,fw-cfg-mmio` |
| `flash@20000000` | `0x2000_0000` + `0x2200_0000` | 各 `0x200_0000` | — | `cfi-flash` |
| `pci@30000000` | `0x3000_0000` | `0x1000_0000`（256 MiB） | — | `pci-host-ecam-generic` |
| `platform-bus@4000000` | — （`ranges` 从 `0x0400_0000`，长 `0x200_0000`） | — | — | `qemu,platform` / `simple-bus` |

**最高 MMIO 地址 = `pci@30000000` 的结束 `0x4000_0000`**（`flash` 的 `0x2400_0000` 结束更小）。

> **对 `ADR-0011` 的 X12 的独立确认**：`ADR-0011` 说"已知它们全落在 `0x0–0x4000_0000` 内（X12 因此而来）"。本轮**逐节点列全后确认成立**，且给出**上界恰好是 `0x4000_0000`**（由 `pci@30000000` + `0x1000_0000` 决定）。
> **结论**：`ADR-0011` 的 MMIO 窗口（`0xFFFF_FFC0_0000_0000 + P`）需要覆盖 `P ∈ [0, 0x4000_0000)`；该窗口按定义覆盖整个 39 位物理空间，**故足够**。
>
> **两条对 `04-dev` 的补充**（本轮实测新增，其设备表里没有）：
> 1. **`fw-cfg@10100000`**（`qemu,fw-cfg-mmio`，长 `0x18`）——QEMU 的 fw_cfg 接口；
> 2. **`flash@20000000` / `@22000000`**（`cfi-flash`，各 32 MiB）——`pflash` 设备，**v1 不使用**；
> 3. **`platform-bus@4000000`** 的 `ranges` 展开为 `0x0400_0000`–`0x0600_0000`，落在低 1 GiB 内。
>
> 这三条**不影响** `ADR-0011` 的结论（窗口用"+P"覆盖整个物理空间，不依赖设备清单），但**说明 `04-dev` 的设备表不是穷尽的**。

### 4.3 委派位（`[转述]`，队长本轮实测的 OpenSBI 横幅 + 其更正）

| CSR | 值 | 含义 |
|---|---|---|
| `MIDELEG` | `0x0000000000001666` | bit 1 (SSI) / 5 (STI) / 9 (SEI) ⇒ **S 模式收得到三种中断**，`06` 的 E-9 可落实 |
| `MEDELEG` | `0x0000000000f4b509` | 见下 |

`MEDELEG = 0xf4b509` 的位：**已委派** bit 0(取指地址未对齐)、3(ebreak)、8(**ecall from U** ⇒ 系统调用入口)、10、12(**取指页故障**)、13(**load 页故障**)、15(**store 页故障**)；**未委派** bit 1(取指访问故障)、**2(非法指令)**、4/5(load 未对齐/访问故障)、6/7(store 未对齐/访问故障)、9(ecall from S)。

> 队长先给出过一版**读反**的解码（称 bit 2 已委派），随后**自行更正**。**本文件采用更正后的版本**，其结论与 `06-entry.md` 的 P4 **一致**：`scause=2`（非法指令）**不委派**到 S 模式。
> **对本子系统的意义**：内核自身的**访存故障（1/5/7）同样不委派** ⇒ 它们会落到 M 模式，**不会**变成 S 模式可处理的 `scause`。这与 `01-vm` §1.6 "缺页路径只处理 12/13/15" 的判断**互为佐证**——**能到 S 模式的只有页故障**，访问故障与未对齐都看不见。

---

## 5. 关闭状态与遗留

| 项 | 状态 | 证据 |
|---|---|---|
| **A4** `DT_*` 取值集合 | **可关闭（取值部分）** | §1.1 本机 SDK 头文件 + §1.2 `libc` crate；§1.4 给出 `static_assert` |
| **A8** Sstc / `stimecmp` | **可关闭** | §2.1 设备树 `sstc` + §2.2 **本机实证写读成功**；结论 §2.3：**直接用 `stimecmp`** |
| **A10** OpenSBI 占用字节数 | **可关闭** | §3.2 **320 KiB（`0x50000`）**，两个 `mmode_resv` 节点；RAM `0x8000_0000`/128 MiB 独立确认（§3.3） |

**遗留（本轮未能取得，如实登记，不得编造）**：

1. **`struct linux_dirent64` 的字段布局**——`d_ino`/`d_off`/`d_reclen`/`d_type`/`d_name` 的顺序与对齐**未取得一手来源**（本机无 musl/glibc 头文件；`libc` crate 的 `dirent64` 未逐字核对）。**A4 的关闭不覆盖这一项。**
2. **QEMU `virt.c` 源码里的 `399193`**——网络受限（`raw.githubusercontent.com` 与 `github.com` blob 视图本轮均不可用），**未复核**。`04-dev` P7 的该半句仍为 `[转述]`。
3. **`mmode_resv1` / `mmode_resv0` 两个节点的分工**（为何是 256 KiB + 64 KiB 而不是一块）**未查**——不影响结论（合计 320 KiB 已确定），故不追。

**临时产物**：全部测量产物在 `.tmp-t9/`（DTB、DTS、荷载源码、`guest.ram`、`libc.crate`），**本文件交付后即删**。
