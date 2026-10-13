# OS 制作标准

> **性质**：参考标准（Reference Standard）。本文件规定**做成什么样才算合格**，不规定什么时候做。
> **版本**：v2.11（**v2.11 执行 ADR-0019：F1 的模板例外**）；旧记录：v2.10（**v2.10 执行 ADR-0017/0018：接口形状七条、命名统一与入口落点**）；旧记录：v2.9（v2.8 执行 ADR-0010…0013；**v2.9 执行 ADR-0014…0016：`Dir::Write`、模块表与门禁、编码约定七条**）；旧记录：v2.8（v2.0 架构级重写；v2.1 附录 D；v2.2 澄清 S3.2；v2.3 附录 D 效力分级；v2.4 新增 S3.7；v2.5 新增 S4.7 与附录 E；v2.6 新增 S4.8；v2.7 订正工具链；**v2.8 执行 ADR-0010…0013：`Cap` 形态、地址窗口改 higher-half、fork 继承闸门、S5.3 重写**）
> **状态**：生效
> **范围**：只涉及本系统的制作。技术选型的外部调研与思想谱系见随附参考文档，不进入本标准。

---

## 第 0 章 标准本身

### S0.1 效力顺序

```
1. 本文件
2. include/ 下的接口头文件（接口即契约）
3. CI 门禁的判定结果
4. 现有代码
5. 个人直觉
```

**代码与标准冲突时：改代码，不改标准——除非走 S0.3。**

### S0.2 违规的定义

下列任一情况构成违规，**违规不算"暂时先这样"，算系统已损坏**：

- 存在未通过 `make test` 的提交进入主线
- 存在没有验收方式的已合并特性
- 存在绕过 CI 门禁的代码（`-Wno-*`、注释掉检查、跳过测试）
- 为了让测试变绿而修改测试断言，且无对应 ADR
- 同时打开两个以上未完成的工作项（见 S7.2）
- 第 2 章的不变式被违反且无 ADR

### S0.3 修订程序

任何条款改动必须：

1. 写一份 ADR（模板见 S7.4），说明为什么原条款是错的
2. 版本号 +0.1（条款级）或 +1.0（结构级）
3. 在 S0.4 登记

**紧急例外**：允许临时违反某条，但必须在 48 小时内补 ADR，否则该改动必须回退。

### S0.4 版本记录

| 版本 | 日期 | 改了什么 |
|---|---|---|
| v1.0 | 2026-10-10 | 建立 |
| v2.0 | 2026-10-10 | 架构级重写：确定为纯宏内核；确立能力为核心抽象；重划模块；删除全部时间安排内容 |
| v2.1 | 2026-10-10 | 新增附录 D：能力化对各模块的义务、与 POSIX 的三处真实冲突、跨模块横向改动与优先顺序（**程序违规：本行变更未附 ADR，由 ADR-0005 补正**） |
| v2.2 | 2026-10-10 | S3.2 范围澄清：依赖矩阵是编译期引用规则，不是运行时授权规则；模块不设层号（ADR-0004） |
| v2.3 | 2026-10-10 | 附录 D 效力分级：D.1/D.2/D.3 规范性，D.0/D.4/D.5 说明性（ADR-0005） |
| v2.4 | 2026-10-10 | 新增 **S3.7 能力模型**（对象类型 × 权利全表）；执行 ADR-0006：新增验收项 **V3b**、D.3 第 6 条由承诺改为可验收要求、附录 D.1 与能力表对齐 |
| v2.5 | 2026-10-10 | 新增 **S4.7 函数式代码风格**（F1–F13 + 门禁表）与 **附录 E 常用场景代码样式**（ADR-0007） |
| v2.6 | 2026-10-10 | 锁定语言版本 **C++20** 与构建工具链（**禁止 Apple clang**，实测无 RISC-V 后端）；新增 **S4.8**；S4.1 补 `-std=c++20`、目标三元组与 `constinit` 要求（ADR-0008） |
| v2.7 | 2026-10-10 | **工具链订正**：`ld.lld` 在本机不可得（macOS 14 为 Homebrew Tier 3）；链接器改用**已装的** GNU `riscv64-elf-ld`，检查工具改用同源 `riscv64-elf-*`。链路端到端实测通过（ADR-0009） |
| v2.11 | 2026-10-12 | 执行 ADR-0019（**M0-3 实现过程中发现**）：**F1** 的位置要求分两类——模板进 `include/kernel/<模块>/core_*.hpp`，非模板留 `src/<模块>/core_*.cpp`，跨 TU `constexpr` 用「实现 + 转发」；**S6.7** 补门禁扫描范围与实现现状 |
| v2.10 | 2026-10-12 | 执行 ADR-0017/0018（**均为接口层裁决，不改条款语义**）：**S3.7.4** 补 `blk_flush` 的权利需求 = `Write`；**S3.1** 的 `syscall` 行补"引导编排"（不设 `boot` 模块）。其余七条接口形状裁决与六处命名统一属接口层，不写入标准 |
| v2.9 | 2026-10-12 | 执行调研批次二（ADR-0014…0016）：**`Dir` 新增 `Write`**（派生基线，`Dir` 6→7、专属权利 25→26）；**模块表与门禁**（`user` 并入 `syscall`、`arch` 补用户内存访问、锁序表归 `cap`、新增 **S6.7 门禁归属**、禁 `reinterpret_cast`）；**编码约定七条**（新增 **F14** 值类型默认成员初始化器、`Frame` 引导默认值、失败语义、S4.3 推迟项、D.3 措辞限定、V9/V14 判据） |
| v2.8 | 2026-10-12 | 执行调研批次一（ADR-0010…0013）：**C2** 三条途径正交；**S3.7.3** 无权利类型的退化 `Spec`；**S3.7.6 R1** `Cap<T,G,S>` 带默认值、第三参必须是值；**S3.7.4** 继承不要求 `Transfer`；**S5.2/S5.3** 重写（编号为主键、38 项、V13 补 `sendmsg`/`recvmsg`）；**S6.3** 补 C6 与「地址空间隔离」两行；**附录 D.2** 三处冲突落定；**附录 E.2/E.12** 重写 |

---

## 第 1 章 系统定义

### S1.1 一句话定位

在 QEMU 上从零自研的、C++ 编写的 RISC-V 64 位宏内核。**内部以「能力」为唯一授权抽象；对外提供 Linux syscall ABI，可直接运行静态链接的真实用户程序。**

### S1.2 锁定项

| 项 | 值 |
|---|---|
| 内核形态 | **纯宏内核**（单一地址空间、单一特权域；不引入服务用户态化机制） |
| 核心抽象 | **能力**（不可伪造、可传递、只能衰减的引用） |
| 授权模型 | 能力式。**不存在 root，不存在基于身份的环境权威** |
| 目标平台 | `riscv64`，QEMU `-machine virt`，OpenSBI 提供，**纯 S 模式** |
| 真机 | 不支持 |
| 语言 | **C++20**（`-std=c++20`），**仅限 S4.1 允许的子集** |
| 对外 ABI | Linux syscall 编号与语义（riscv64） |
| 用户态程序 | 静态链接；`busybox` 为最终验收 |

### S1.3 范围外（Out of Scope）

以下内容在 v1 内**明确不做**，任何实现都不得假设它们存在：

| 类别 | 具体项 |
|---|---|
| 架构 | SMP / 多核；微内核化；服务用户态化；能力撤销（revocation） |
| 内存 | swap；页面置换到磁盘 |
| 网络 | 协议栈 |
| 安全 | 多用户；权限位模型；能力的形式化验证 |
| 存储 | 动态链接 / 共享库；日志式文件系统的完整事务语义 |
| 设备 | 图形；音频；USB；网络设备 |
| 其他 | 性能优化（v1 只追求正确性）；真机移植 |

### S1.4 借用与参照规则

| 对象 | 允许方式 |
|---|---|
| 工具链、QEMU、OpenSBI、设备树 | **直接使用**（不自行实现） |
| virtio 等协议细节的驱动代码 | **先抄后写**：允许移植可用实现，必须在 ADR 标注来源与"待重写"状态 |
| 教学内核与开源 OS（xv6、rCore、SerenityOS、Linux 片段） | **只读不抄** |
| 规范与手册（RISC-V 特权规范、musl、man-pages） | 查询式引用 |

**驱动之外的任何内核机制，不得照抄。**

---

## 第 2 章 核心不变式

**本章是全系统的最高技术约束。任何模块的任何代码都不得违反。**

### C1 无环境权威

没有任何身份能自动获得权力。内核中**不得存在**依据 uid/gid/进程名/路径字符串而授予权限的判断。权力的唯一来源是被持有的能力。

### C2 能力的三种获取途径（穷尽）

| # | 途径 | 由谁提供 |
|---|---|---|
| 1 | 从父进程继承 | `proc` + `cap`（`fork` 语义） |
| 2 | **从已有能力派生** | **`cap`（本系统的原创部分）** |
| 3 | 通过通道接收 | `ipc` |
| 3' | 通过 `SCM_RIGHTS` 接收 | `syscall` + `ipc`（POSIX 原生途径，等价于 3） |

**除上述途径外，不得存在任何获得能力的方法。** 特别地：不存在"按名字查找能力"的全局接口。

**三条途径彼此正交，各自的闸门不同**（ADR-0012）：

| 途径 | 闸门 |
|---|---|
| 1 继承 | `Process::Spawn` + **子集不变式**。**不要求每份能力的 `Transfer`** |
| 2 派生 | 编译期衰减（C3/C4）；无需运行时权利 |
| 3 通道接收 | **`Transfer`** |

> 把途径 1 与途径 3 的闸门混为一谈，会使继承**恒失败**（子进程能力空间为空）。

### C3 单调衰减

派生的结果**永远不能拥有比源更多的权力**。`Rights` 集合运算只允许取子集与求交，不允许并集。

### C4 能力必须是类型，不是约定

"不可伪造"由**编译器**保证，不由注释或纪律保证：

- 能力以类型表示（如 `Cap<T, Rights>`），衰减以类型转换表示
- **禁止裸指针跨越模块接口边界**（见 S3.3）
- 违反此条即退化为"带注释的 fd 表"，系统失去意义

### C5 POSIX 是能力的视图，不是独立真相来源

- 路径 = 对目录能力的**图遍历**
- fd = 能力的**整数别名**
- POSIX 层**不得存储独立的权限状态**；它只能查询能力

### C6 能力的边界：它管什么、不管什么

| 问题类 | 是否由能力解决 |
|---|---|
| 权限绕过 / confused deputy | ✅ 解决 |
| 资源生命周期泄漏（fd 泄漏、内核对象 use-after-free） | ✅ 解决 |
| **数据竞争** | ❌ **不解决** |

**宏内核是单一共享地址空间，能力不构成隔离边界，因此不阻止竞争。并发由 S4.6 的锁协议负责。**

> 这条限制必须显式记录，以免误以为能力提供了并发安全。

---

## 第 3 章 模块划分

### S3.1 模块清单

模块分为三类：**通用模块**、**机制模块**（M）、**策略模块**（S），另有用户侧。

#### 通用模块

| 模块 | 职责 | 明确不负责 |
|---|---|---|
| `lib` | 无依赖工具：`Result<T,E>`、`Span<T>`、`Bitmap`、`IntrusiveList`、`kprintf`、`Cap<T,Rights>` 的类型定义与 `Rights` 集合运算 | 任何内核对象的语义；任何分配策略；不依赖任何其他模块 |

#### 机制模块（M）

| 模块 | 职责 | 明确不负责 | 维护的不变式 |
|---|---|---|---|
| `arch` | RISC-V 适配层：trap 入口、CSR 读写、上下文切换、时钟、控制台输出、页表硬件操作、SBI 调用、**用户内存的受限访问原语**（S4.4 的底层） | 任何策略；任何对象生命周期 | — |
| `cap` | 能力表：能力的表示与存储（对象头 + 引用计数）、派生与衰减运算、按类型查找 | 对象的语义；谁能派生（由各模块接口约定） | **C3、C4** |
| `vm` | 物理页帧分配、页表构建、映射/解映射、TLB 刷新、内核堆 | 谁有权映射（由能力决定）；不做页面置换 | 地址空间隔离 |
| `tcb` | 执行体：线程表示、上下文、持有哪个能力空间、状态机（ready/running/blocked） | 调度策略（属 `sched`） | 上下文切换无泄漏 |
| `ipc` | 通道：能力传递的唯一内核渠道、同步/异步消息、`SCM_RIGHTS` 语义支持 | 消息语义解释 | C2 途径 3 |

#### 策略模块（S）

| 模块 | 职责 | 明确不负责 | 维护的不变式 |
|---|---|---|---|
| `sched` | 调度策略：`Scheduler` 抽象 + 具体实现 | 线程的表示与状态存储（属 `tcb`） | — |
| `dev` | 设备抽象与驱动：`Device`/`BlockDevice`/`CharDevice`、驱动注册、UART、virtio-blk | **不得依赖 `sched`**（见 S3.2 注） | 驱动不越权访问硬件 |
| `fs` | VFS：`Inode`/`Dentry`/`File`/`FileSystem` 抽象、路径解析（= 能力图遍历）、initramfs、磁盘文件系统 | 缓存策略之外的内存管理 | 路径解析 = 能力遍历 |
| `proc` | 进程：地址空间 + 能力空间 + 线程的组合、ELF 加载、`fork`/`exec` 语义 | 调度策略 | C2 途径 1 |
| `syscall` | 系统调用层：参数校验、能力查找与衰减、转发；**并承担 `user` 侧的 POSIX 视图**（路径→能力遍历、fd→能力别名）与**引导编排**（`boot_seq` / `init_caps`，ADR-0018） | 任何策略 | **C1、C5** |

#### 用户侧

| 模块 | 职责 |
|---|---|
| `user` | **不是独立模块**：其"POSIX 视图"职责已并入 `syscall`（C5）；静态链接的用户程序不属于内核。**S3.2 不为其设行列**（ADR-0015） |

### S3.2 依赖矩阵（CI 强制检查）

**规则：只允许依赖下表标 ✓ 的模块。横跨、反向、同层横向依赖一律违规。**

> **本表是「编译期引用规则」，不是「运行时授权规则」**（范围澄清见 ADR-0004）。
> 它回答"代码里谁能引用谁的接口"，由 CI 强制；它**不**回答"运行时谁有权对什么做什么"——后者由第 2 章的不变式与能力派生决定。
> 两者正交，不可互相替代：`fs` 在代码上有权引用 `vm` 的接口（本表允许），但**运行时必须持有相应能力才能成功调用**。
> **模块不设层号**（理由：OS 的依赖存在回调与环——中断自 `arch` 上来唤醒 `tcb`，缺页自 `vm` 上来回到 `proc`——栈式分层无法表达）。

| 依赖方 ↓ ＼ 被依赖 → | lib | arch | cap | vm | tcb | ipc | sched | dev | fs | proc | syscall |
|---|:--:|:--:|:--:|:--:|:--:|:--:|:--:|:--:|:--:|:--:|:--:|
| **lib** | — | ✗ | ✗ | ✗ | ✗ | ✗ | ✗ | ✗ | ✗ | ✗ | ✗ |
| **arch** | ✓ | — | ✗ | ✗ | ✗ | ✗ | ✗ | ✗ | ✗ | ✗ | ✗ |
| **cap** | ✓ | ✗ | — | ✗ | ✗ | ✗ | ✗ | ✗ | ✗ | ✗ | ✗ |
| **vm** | ✓ | ✓ | ✓ | — | ✗ | ✗ | ✗ | ✗ | ✗ | ✗ | ✗ |
| **tcb** | ✓ | ✓ | ✓ | ✓ | — | ✗ | ✗ | ✗ | ✗ | ✗ | ✗ |
| **ipc** | ✓ | ✓ | ✓ | ✓ | ✓ | — | ✗ | ✗ | ✗ | ✗ | ✗ |
| **sched** | ✓ | ✗ | ✓ | ✗ | ✓ | ✗ | — | ✗ | ✗ | ✗ | ✗ |
| **dev** | ✓ | ✓ | ✓ | ✓ | ✗ | ✓ | **✗** | — | ✗ | ✗ | ✗ |
| **fs** | ✓ | ✗ | ✓ | ✓ | ✗ | ✓ | ✗ | ✓ | — | ✗ | ✗ |
| **proc** | ✓ | ✓ | ✓ | ✓ | ✓ | ✓ | ✗ | ✓ | ✓ | — | ✗ |
| **syscall** | ✓ | ✓ | ✓ | ✓ | ✓ | ✓ | ✓ | ✓ | ✓ | ✓ | — |

**两条刻意收紧的规则（不是笔误）：**

1. **`dev` 不得依赖 `sched`**。驱动的语义是"发起 I/O"，不是"让谁睡眠"。v1 的驱动以轮询完成 I/O；将来需要阻塞 I/O 时，用 `lib` 层定义的等待者抽象把唤醒动作回传，而不是让驱动 include 调度器。
2. **`tcb` 不得依赖 `sched`**，方向是 `sched → tcb`。这样调度策略可替换而不触及线程表示。

**CI 实现**：脚本从 `#include` 图生成实际依赖，与上表逐格比对，出现任何一格 ✗ 却存在依赖即构建失败。

### S3.3 接口规范

- 每个模块对外只暴露 `include/kernel/<module>/<thing>.h`
- **接口头文件不得包含实现细节**：不得出现内部结构体定义、不得 `#include` 实现文件、不得暴露所有权不明的裸指针
- **禁止裸指针跨越模块接口边界**（C4 的执行方式）。跨模块传递对象一律使用能力类型或显式的所有权类型
- 每个接口头文件顶部必须有 3 行注释：**本模块负责什么 / 不负责什么 / 谁负责它的失败**
- 命名空间：`kernel::<module>::`；头文件中禁止 `using namespace`

### S3.4 能力的作用域规则

| 问题 | 规则 |
|---|---|
| 谁能分配能力表项 | 只有 `cap` 模块 |
| 谁能创建某类型的能力 | 只有该类型所属模块，通过 `cap` 的工厂接口 |
| 谁能衰减能力 | 任何持有者，但只能通过编译期类型转换 |
| 跨类型派生 | 必须经过目标类型所属模块的接口，不得由持有者自行构造 |

### S3.5 不变式的归属

| 不变式 | 归属模块 | 验证方式 |
|---|---|---|
| C1 无环境权威 | `syscall`（唯一入口）+ 全局 | 源码关键词扫描：不得存在基于 uid/gid 的授权判断 |
| C2 三途径 | `proc`（途径 1）、`cap`（途径 2）、`ipc`/`syscall`（途径 3） | 接口审查 + 测试 |
| C3 单调衰减 | `cap` | **L1 hosted 单元测试（核心验收项）** |
| C4 类型强制 | `lib`（类型定义）+ CI | 编译期 + 裸指针跨层检查 |
| C5 POSIX 是视图 | `syscall` | 审查：POSIX 层无独立权限状态 |
| C6 并发不归能力管 | `sched` + 锁协议 | 审查 |

### S3.6 文件布局

```
include/kernel/<module>/<thing>.h     对外接口
src/<module>/<thing>.cpp              实现（副作用外壳）
src/<module>/core_<主题>.cpp          纯核心（F1：不得含副作用）
src/arch/riscv64/                     架构相关实现
tests/hosted/<module>/                L1 单元测试（用户态编译）
tests/e2e/                            L2 端到端测试
docs/adr/                             ADR
docs/verify/                          验收记录
```

---

### S3.7 能力模型（对象类型 × 权利）

**依据**：ADR-0006。本节是**本标准的架构骨架**——S3.1 的模块划分是从它推导出来的。

**本表是 v1 的最小集。** 新增对象类型或权利须走 S7.4 的 ADR 程序。

#### S3.7.1 权利分层

| 层 | 性质 | 成员 |
|---|---|---|
| **通用权利** | 描述"这份能力本身能怎么动"，与对象类型无关 | `Duplicate`、`Transfer` |
| **专属权利** | 描述"能对对象做什么"，每个对象类型各自定义 | 见 S3.7.2 |

- `Duplicate`：在本能力空间内**复制**（对应 `dup`）
- `Transfer`：交给**其他主体**（对应 `SCM_RIGHTS`）

#### S3.7.2 带权利的对象类型（7 个，共 **26** 个专属权利）

| 对象类型 | 实现模块 | 专属权利 |
|---|---|---|
| `Frame` | `vm` | `Read` `Write` `Execute` `Map` |
| `Process` | `proc` | `Signal` `Wait` `Spawn` |
| `Channel` | `ipc` | `Send` `Recv` |
| `Dir` | `fs` | `Lookup` `Read` `Create` `Unlink` `RenameSource` `RenameTarget` **`Write`** |
| `File` | `fs` | `Read` `Write` `Seek` `Truncate` `GetAttr` `Execute` |
| `BlockDevice` | `dev` | `Read` `Write` |
| `CharDevice` | `dev` | `Read` `Write` |

#### S3.7.3 无权利的对象类型（2 个）

**持有即全权。** 依据 R6。

| 对象类型 | 实现模块 | 理由 |
|---|---|---|
| `AddressSpace` | `vm` | 只有一个候选权利，权利表多余 |
| `Thread` | `tcb` | v1 不向用户授予（S5.3 不含 pthread） |

**退化规定**（ADR-0010）：无权利类型的 `Spec` 是**零掩码单值类型**——`full() == {}`、`permits` **恒真**、`intersect` 返回自身。`Cap<T>` 与 `Cap<T, G>` 均可写，但 `S` 只有一个合法值。

#### S3.7.4 权利之间的关系

**前置关系**（由 `syscall` 层检查；**不引入复合权利类型**）：

| 操作权利 | 前置权利 |
|---|---|
| `Dir::Create` / `Dir::Unlink` / `Dir::RenameSource` / `Dir::RenameTarget` | `Dir::Lookup` |
| 覆盖式重命名 | 目标目录额外需要 `Dir::Unlink` |
| `Frame::Map` | 映射保护不得超出该 `Frame` 的 `Read`/`Write`/`Execute` |
| `Process::Spawn` | 新进程得到的能力必须是父进程能力的**子集**（C2 途径 1） |
| `Process::Spawn`（继承的闸门） | **不要求每份能力的 `Transfer`**——继承与跨主体传递是两条正交途径（ADR-0012） |

**强弱序**：弱权利被强权利包含；持有强权利时，弱权利的存在与否不改变语义。v1 无此类权利对，规则保留备用。

**单调衰减的落地方式**：派生时若请求的权利超出源，**不报错，静默降级到源的权利**（C3 的实现方式）。

**v1 不强制的关系**（记录在案，强制须走 ADR）：`Frame::Write` 与 `Frame::Execute` 的互斥（W^X）；`Dir::RenameSource` 单独存在时的提权路径。

**派生基线**（ADR-0014）——目录能力如何授权对子对象的操作：

| 源能力 | 派生目标 | 权利上限 |
|---|---|---|
| `Dir::Lookup` | `Cap<File>` | `{Read, Seek, GetAttr, Execute}` |
| `Dir::Lookup` | `Cap<Dir>` | `{Lookup, Read}` |
| **`Dir::Lookup` + `Dir::Write`** | `Cap<File>` | 上述 **∪ `{Write, Truncate}`** |
| `Dir::Create`（**创建了新对象**时） | 该新对象 | **该类型的全部专属权利** |
| `Dir::Unlink` / `Dir::RenameSource` / `Dir::RenameTarget` | 不派生能力 | — |
| 其余 | 只能显式 `attenuate` | 越权**静默降级** |

> **`Dir::Write` 的语义**：可在本目录内对**已存在的**对象请求数据写权利（POSIX「目录写权限」在能力模型里的对应物）。

**引导默认值**：引导时铸造 `Frame` 能力的默认权利为 **`{Read, Map}`**（最小授权；需要写帧的位置显式 `attenuate` 出 `Write`）。

**失败语义**：

| 场景 | 规定 |
|---|---|
| 请求的保护位**超出**源权利上限 | **静默降级**到上限，不报错 |
| `mmap(fd >= 0)`（文件映射） | **`ENODEV`**——v1 只支持匿名映射 |
| `brk` 收缩 | 返回**新的 brk 值**；不释放已映射页（v1 不做页回收） |

**驱动的写序**（ADR-0017）：`blk_flush` 的权利需求是 **`Write`**——**不新增 `Flush` 权利**（依据 R4）。V12 的"重启后数据仍在"靠它表达提交点。

#### S3.7.5 能力的来源

**每次把能力安装进槽位时，记录其来源槽位。** 这一条规则统一覆盖三种情形：

| 情形 | 来源槽位 |
|---|---|
| 引导创建 | 无 |
| 同空间派生 | 源槽位 |
| 跨进程接收 | 发送方槽位 |

**可验收**：见 S6.4 的 V3b。

#### S3.7.6 划分规则

| # | 规则 |
|---|---|
| **R1** | 对象类型是类型参数，权利是集合：`Cap<T, G, S>`。**后两参必须带默认值**（`G` 默认 `lib::GAll`，`S` 默认 `T::full()`），故 `Cap<T>` 是合法的"全权"简写；**`S` 必须是值（NTTP），不能是类型**（ADR-0010） |
| **R2** | **如果两个权利永远一起出现，它们就是同一个权利。** 只问"能否独立授予" |
| **R3** | 类型划分依据是**操作集合**，不只是权利集合 |
| **R4** | 划分只发生在"最小授权单元"处；不为对称或将来可能需要而拆 |
| **R5** | 权利分通用层与专属层 |
| **R6** | **只有一个权利的权利表等价于没有权利表** |

---

## 第 4 章 代码标准（可机械检查）

### S4.1 C++ 子集

**编译旗标（写在构建脚本，不得局部覆盖）**

```
-std=c++20 --target=riscv64-unknown-elf
-ffreestanding -fno-exceptions -fno-rtti -fno-threadsafe-statics
-fno-use-cxa-atexit -nostdlib -nostdinc++
-march=rv64gc -mabi=lp64 -mcmodel=medany -mno-relax
-Wall -Wextra -Werror -Wvla -Wframe-larger-than=4096
```
**语言版本**：`-std=c++20`。**目标三元组**：`riscv64-unknown-elf`。**工具链见 S4.8。**

> 本标准此前未声明语言版本，但"允许"清单已含 `<span>` 与 `<bit>`——两者均为 C++20 头文件，故 **C++20 是最低要求**（ADR-0008）。

**命名空间作用域的可变对象**：F4 允许的「单一命名的所有者」必须标注 **`constinit`**，以保证无动态初始化。

**禁止**：异常；RTTI（`dynamic_cast`、`typeid`）；会分配的 STL 容器；`std::function`；iostream；`<thread>`/`<mutex>`/`<future>`；函数内静态局部变量；带非平凡构造函数的全局对象；虚继承；多重继承（纯接口除外）。

**必须自行提供**：`operator new`/`delete`；`memcpy`/`memset`/`memmove`/`memcmp`；`__cxa_pure_virtual`；panic/assert。

**另有两条禁令**（C4 的伪造途径，ADR-0015）：**`reinterpret_cast`** 全项目禁止（唯一豁免点在 `arch` 且须登记）；**对 `Cap`/`Handle` 对象使用 `memcpy`** 禁止。

**允许**：模板；`constexpr`；`enum class`；`std::atomic`；`<type_traits>`；`<array>`；`<span>`；`<bit>`；placement new；`static_assert`；单继承抽象基类。

**放开顺序**：先以 `-nostdinc++` 全禁，再逐个放开，每放开一个须验证可链接且通过 S4.2。

### S4.2 二进制体检（每次构建强制）

| 检查 | 期望 |
|---|---|
| 无 C++ 运行时符号（`__cxa_*`、`_Unwind*`） | 空 |
| 无异常表（`.eh_frame`、`.gcc_except_table`） | 空 |
| 无 libc 符号（`malloc`/`free`/`printf`，除自行实现的） | 空 |
| 无未解析符号 | 空 |
| 无 RTTI 类型信息（允许虚函数表，不允许 `type_info`） | 仅 vtable |

**本条款的意义：纪律由 CI 强制执行，不依赖意志力。**

### S4.3 内存协议

- 分配器分层：早期引导分配器 → 页帧分配器 → 内核堆。**不得跳级**
- 谁分配谁释放；跨模块传递所有权必须使用 S3.3 的显式类型
- 禁止隐式分配；**禁止在中断上下文中分配**
- 禁止裸 `new` 后忘记 `delete`：要么 RAII 包装，要么显式所有权类型
- **登记的推迟项**：将来允许在 **trap 上下文做一次无阻塞分配**。触发条件：`vm` 的缺页路径需要按需分配帧（v1 不做缺页，故当前禁止）

### S4.4 用户输入不可信

任何来自用户态的指针 / 长度 / 句柄，**必须**先验证（在地址空间内、对齐、可写性）再解引用。**禁止**直接信任用户传入的任何值。**无例外。**

### S4.5 错误处理

| 情形 | 手段 |
|---|---|
| 可预期失败（参数错、资源耗尽、对象不存在） | 返回 `Result<T,E>`，向上传播 |
| 内部不变式被破坏 | `ASSERT` → `panic` |
| 不可恢复的内核错误 | `panic` |

**禁止**：用 `panic` 处理用户输入；用返回值处理不变式破坏；静默忽略 `Result`（`(void)` 掉需注释说明）。

### S4.6 锁协议（并发归此，不归能力）

- 所有锁必须有 RAII guard，**禁止手写 lock/unlock 配对**
- 每把锁必须声明 **lock level**；只允许获取 **level 更大**的锁
- 锁的 level 必须写在接口头文件中，并维护一张全项目锁序表
- **锁序表的归属是 `cap` 模块**；形态为 `docs/lock-order.md`（锁名 / level / 持有者模块 / 用途）
- **新增锁必须先在表里登记**；未登记的锁不得出现在代码里
- **门禁**：CI 从源码抽取 `LockLevel::` 的取值集合与表比对，不一致即失败（ADR-0015）
- 中断上下文禁止获取会睡眠的锁
- 睡眠时不得持有任何自旋锁

---

### S4.7 代码风格（函数式）

**依据**：ADR-0007。内核不可能整体函数式——它的存在意义就是可变状态。因此本节规则都围绕一条分工：

> **纯核心做全部计算与决策；副作用外壳只做效果。**

#### S4.7.1 规则

| # | 规则 | 门禁 |
|---|---|---|
| **F1** | **纯核心 / 副作用外壳分离。** 纯代码必须落在 **`core_*` 文件**里：**非模板**在 `src/<模块>/core_*.cpp`，**模板**在 `include/kernel/<模块>/core_*.hpp`（ADR-0019）。其中禁止 `volatile`、内联汇编、分配、以及对 `arch::` / `dev::` 的调用。需要跨 TU 做常量表达式求值的非模板纯函数用「**实现 + 转发**」：`constexpr` 实现留内部，公开 API 是普通函数 | CI：源码扫描 + 调用图 |
| **F2** | **纯粹性由 `static_assert` 证明。** `core_*` 中每个标记为纯的函数必须至少有一条 `static_assert` 在常量表达式中求值它。无法 `constexpr` 的纯函数不得放入 `core_*`（例外须 ADR 登记） | CI：`static_assert` 覆盖率脚本 |
| **F3** | **不可变优先。** 局部变量默认 `const`；参数默认 `const`；值类型（数据聚合）**不提供 setter**，构造即冻结 | clang-tidy `readability-non-const-parameter` |
| **F4** | **命名空间作用域不得有可变对象。** 模块的可变状态必须是**单一命名的所有者**，且只能经该模块接口访问；禁止 `extern` 可变全局跨模块 | CI：AST 扫描命名空间作用域非 const 变量 |
| **F5** | **错误走 `Result<T,E>`。** 禁止用 `bool` 或错误码表示可预期失败；组合用 `transform` / `and_then` / `or_else` / `value_or`（命名对齐 `std::expected`，ADR-0008） | `[[nodiscard]]` + clang-tidy `bugprone-unused-return-value` |
| **F6** | **禁止无界递归。** 递归深度必须有**编译期可见**的上限 | clang-tidy `misc-no-recursion`（例外须 ADR 登记） |
| **F7** | **策略用模板注入。** 编译期已知的实现集合用模板参数（零开销）；运行期多态**只用于能力接缝**（S3.3 的纯接口） | 二进制体检（S4.2 已覆盖分配）+ 关键词扫描 |
| **F8** | **组合优于继承。** 单继承抽象基类只可作为**纯接口**：无数据成员、无实现 | 审查 + CI：抽象基类尺寸断言 |
| **F9** | **无输出参数。** 禁止 `T* out` 形式的输出参数；用返回值或结构化返回 | clang-tidy `readability-non-const-parameter` + 审查 |
| **F10** | **用 `Span<T>` 表达"指针 + 长度"，用 `Optional<T>` 表达缺失。** 裸指针不得跨越模块接口（C4 / S3.3 已有） | CI：接口头文件扫描 |
| **F11** | **小函数、浅嵌套。** ≤ 40 行、≤ 3 层嵌套；用提前返回与 `and_then` 链替代深层嵌套 | clang-tidy `readability-function-cognitive-complexity` + 行数脚本 |
| **F12** | **效果显式、查询与命令可区分。** 修改参数或状态者用祈使式动词（`write_csr` / `push` / `take`）；只读计算用 `is_` / `to_` / `from_` 或名词化。**禁止"看起来是查询、实际有副作用"的函数** | 审查（**本表唯一无机器门禁的规则**，如实标注） |
| **F13** | **编译期优先。** 能在编译期算的不在运行期算；权利掩码、页表位域、协议常量、`sizeof` 断言必须编译期 | `static_assert` + 审查 |
| **F14** | **值类型必须带默认成员初始化器**（如 `bool read = false, ...`），使其可用**部分指定初始化**构造 | `-Wmissing-designated-field-initializers`（经 S4.1 的 `-Werror` 生效；ADR-0016 实测） |

> **F2 是本节的机制核心**：一个函数如果能在 `static_assert` 里求值，它就**没有副作用**——因为编译期无法产生副作用。所以"纯"不是靠命名约定，而是靠编译器能否在常量表达式中求值来**证明**。
>
> **F12 无机器门禁**，如实标注：命名是否诚实无法机械判定。

#### S4.7.2 命名与文件

| 对象 | 约定 |
|---|---|
| 类型 | `PascalCase` |
| 函数 | `snake_case` |
| 枚举值 | `PascalCase` |
| 常量 | `constexpr` + `PascalCase` |
| 命名空间 | `kernel::<模块>` |
| **纯核心文件** | `src/<模块>/core_<主题>.cpp` |

**效果函数不需要额外后缀**：模块名已声明效果域（`arch::` 写硬件、`dev::` 触设备、`mm::` 动内存）。

#### S4.7.3 与既有条款的关系

| 条款 | 关系 |
|---|---|
| **C1** | **同构**：C1 要求效果必须显式持有能力；F4 / F12 要求效果必须显式接收参数。**同一不变式在授权层与代码层各写一遍**（ADR-0007 第二节） |
| **C4** | F10 是 C4 在表达方式上的落地 |
| **C6 / S4.6** | 不可变性是并发的**第一道防线**，缩小锁的适用范围；**不替代**锁协议 |
| **S4.1** | F5 的 `Result`、F10 的 `Span`/`Optional` 必须自行实现，不引入 STL 容器 |

---

### S4.8 构建工具链

**依据**：ADR-0008、**ADR-0009**。工具链固定，且**路径写死**，不依赖 `PATH`。

#### S4.8.1 语言版本

**`-std=c++20`。这是推导出的结论，不是偏好**——判据与 ADR-0006 的最小能力集相同：**选能覆盖当前全部已设计用法的最小版本**。

| 已设计的用法 | 位置 | 所需标准 |
|---|---|---|
| 指定初始化器 `.field = value` | 附录 E.7 | C++20 |
| `constinit` | S4.1 / F4 | C++20 |
| Concepts（约束模板策略） | F7 | C++20 |
| `<span>`、`<bit>` | S4.1 允许清单 | C++20 |

**C++23 的升级触发条件**（满足任一即走 S0.3 升版本；参考机器编译器已具备）：

| 触发 | 收益 |
|---|---|
| 需要 `if consteval` | 让 F2 的纯函数同时具备编译期与运行期路径 |
| 需要 `[[assume]]` | 热路径优化提示 |
| 需要 `std::to_underlying` / `std::unreachable` | 需放开 `<utility>` |
| 需要 `std::expected` | 见 S4.8.5 |

**禁止**：C++20 modules（freestanding 内核中不成熟，且与 S3.3「接口即头文件」的契约形式冲突）；协程（需运行期支持）。

#### S4.8.2 工具链锁定

| 角色 | 工具 | 版本下限 | 参考机器实测 |
|---|---|---|---|
| **编译器** | Homebrew LLVM 的 `clang++` | LLVM ≥ 17 | **22.1.6** ✓ |
| 目标三元组 | `riscv64-unknown-elf` | — | ✓ |
| **链接器** | **`riscv64-elf-ld`**（GNU Binutils） | ≥ 2.40 | **2.46.0** ✓ |
| **二进制检查** | **`riscv64-elf-nm` / `readelf` / `objdump`**（与链接器同源） | 同 | ✓ |
| 裸镜像 | `riscv64-elf-objcopy` | 同 | ✓ |
| 调试器 | `lldb` 连 QEMU gdbstub | — | Apple lldb 1500 ✓ |
| 模拟器 | `qemu-system-riscv64` | ≥ 7 | **11.0.0** ✓ |
| 备选编译器（**不默认启用**） | `riscv64-elf-g++` | ≥ 13 | 16.1.0 ✓ |

**路径固定**：构建脚本必须使用 `/opt/homebrew/opt/llvm/bin/clang++` 与 `/opt/homebrew/bin/riscv64-elf-*`，并**同时断言两者的版本**。

**不使用 LTO**：混合工具链（clang 编译 + GNU 链接）在 LTO 下不可靠，且 LTO 非本项目的充分必要条件。

**工具链分属两套**（LLVM 编译 + GNU 链接），这是本机环境约束下的既定妥协（ADR-0009 第五节）。

#### S4.8.3 禁止 Apple clang（实测理由）

`/usr/bin/clang`（Apple clang 15.0.0）**未内置 RISC-V 后端**，实测报错：

```
error: unable to create target: 'No available targets are compatible with triple "riscv64-unknown-unknown-elf"'
```

**因此构建脚本不得依赖 `PATH` 中先出现的 `/usr/bin/clang`。**

#### S4.8.4 不用 `ld.lld`（实测理由）

`ld.lld` 在参考机器上**不可得**，三条障碍均经实测确认：

| 障碍 | 证据 |
|---|---|
| macOS 14 被 Homebrew 降为 **Tier 3**，`lld` 无 `arm64_sonoma` bottle | `Error: lld: no bottle available! This is a Tier 3 configuration` |
| 借用 `arm64_sequoia` 的 bottle 会被 dyld 拒绝 | `minos 15.0` → `built for macOS 15.0 which is newer than running OS` |
| 且它需要 `libLLVM.23.1.dylib`，本机为 LLVM **22.1.6** | `dyld: Symbol not found: __ZN4llvm11raw_ostream5writeEPKcm` |

**因此不得使用 `ld.lld`。** 替代品 GNU `riscv64-elf-ld` 已实测可处理 clang 输出的 RISC-V 目标文件，且链路端到端验证通过（ADR-0009 第三、四节）。

#### S4.8.5 `Result` 的类型来源

| 路径 | 条件 |
|---|---|
| **手写（默认）** | 无依赖；接口对齐 `std::expected` 的命名，以便将来无痛替换 |
| 放开 `<expected>` | 需升 C++23，且须通过 S4.1 的放开验证（可链接、二进制体检通过）；libc++ 在 `-fno-exceptions` 下的行为**必须实测确认** |

**先手写，不阻塞。** 放开 `<expected>` 是优化，不是前置条件。

---

## 第 5 章 接口标准

### S5.1 能力接口

- 能力的创建、查询、衰减、引用释放，**全部**经过 `cap` 模块的接口
- 衰减以类型转换表达，转换函数必须能在编译期确定结果权限集合
- 引用释放遵循 S4.3 的所有权规则

### S5.2 系统调用接口

- `syscall` 是用户态进入内核的**唯一**入口
- 每个系统调用的实现单元只做两件事：参数与用户指针校验（S4.4）、能力查找与衰减（C5）。**不含策略**
- 任何需要权限的判断，只能表现为"是否持有相应能力"，不得表现为"身份是否匹配"

**名字的解析口径**（ADR-0013）：S5.3 使用 POSIX **名字**，但**实际编号以 riscv64 ABI 为准**。一组常见名字在 riscv64 上**不存在**，落到变体：`open`→`openat`、`pipe`→`pipe2`、`dup2`→`dup3`、`mkdir`→`mkdirat`、`unlink`→`unlinkat`、`stat`→`newfstatat`、**`fork`→`clone`**。名字→编号的权威映射由 S5.3 的生成表提供。

### S5.3 承诺的 syscall 范围

**清单以「编号」为主键**（ADR-0013）——分发与 `ENOSYS` 判定都按编号进行。

**但编号不手写在本标准里。** 权威来源是内核 ABI 头文件，由脚本生成：

```
tools/gen-syscalls.sh   →   docs/abi/riscv64-syscalls.tsv   （纳入版本控制，CI 校验）
```

> **理由**：riscv64 的编号属于**内核 ABI**，会随内核版本变动。**手抄进标准的数字必然腐烂。**
> 标准规定"以编号为主键"约束的是**实现层**；**权威编号的唯一来源是生成脚本**——实现层用编号 `switch`，而编号从生成表取。

**承诺的调用集**（按名字列出，共 **38** 项；实际编号以生成表为准）：

| 名字 | 用途 | 备注 |
|---|---|---|
| `read` `write` `close` `lseek` `openat` | 文件 I/O 与打开 | **riscv64 无 `open`** |
| `getdents64` `newfstatat` `fstat` | 目录与元数据 | `stat` 落到 `newfstatat` |
| `mkdirat` `unlinkat` `renameat2` | 目录与改名 | **riscv64 无 `mkdir`/`unlink`/`rename`**；`renameat2` 的存在已实测，编号以生成表为准 |
| `getcwd` `chdir` | 工作目录 | — |
| `brk` `mmap` `munmap` `mprotect` | 内存 | `mprotect` 是附录 D.2 冲突 2 的依赖 |
| `clone` `execve` `exit` `exit_group` `wait4` `getpid` `getppid` `set_tid_address` | 进程生命周期 | **riscv64 无 `fork`**，落到 `clone` |
| `rt_sigaction` `rt_sigprocmask` `rt_sigreturn` `kill` `tkill` | 信号 | `rt_sigreturn` 是信号返回的**唯一**路径 |
| `pipe2` `dup` `dup3` | 管道与复制 | `pipe`/`dup2` 落到 `pipe2`/`dup3` |
| `ioctl` | 设备控制（**仅白名单项**） | 白名单见附录 D |
| **`sendmsg` `recvmsg`** | **能力的通道传递（`SCM_RIGHTS`）** | **V13 的承载接口** |
| `clock_gettime` `nanosleep` | 时间 | — |

**范围之外的 syscall 一律返回 `ENOSYS`。**

**明确登记为范围外**（返回 `ENOSYS`）：`rmdir`、`ftruncate`、`link`/`linkat`、`symlink`/`symlinkat`、`mount`、`umount`、`getuid` 系、`umask`、`chroot`、`sethostname`、`setdomainname`。

**因能力模型而语义受限的调用**：

| 调用 | 口径 |
|---|---|
| `kill` / `wait4` | **`pid` 只在该调用者已持有的 `Cap<Process>` 中解析**；非子进程 → `ESRCH`；`kill(-1, sig)` = 对持有 `Signal` 权利者广播（ADR-0013） |
| `chmod` / `chown` / `seteuid` 等改变身份的调用 | 能力模型中没有原生对应物 → **`EPERM`**（"这个模型里没有对应权力"比"未实现"更诚实）。`st_mode` 的合成规则见附录 D.2 |
| `mprotect` | 权利基线归 `AddressSpace` 对象；**不得放大**（附录 D.2 冲突 2） |

### S5.4 路径与 fd 的语义

| 概念 | 语义 |
|---|---|
| 路径 | 对进程持有的**根目录能力**的图遍历，每一步只能衰减 |
| 进程的根 | 进程启动时被授予的一个目录能力（等价于每进程命名空间） |
| fd | 能力的整数别名，不是全局表的索引 |
| `dup` | 引用计数 +1，不产生新权力 |

---

## 第 6 章 验证标准

### S6.1 三层验证

| 层 | 运行环境 | 验证对象 | 时效 |
|---|---|---|---|
| **L1 hosted** | 宿主用户态编译 | 数据结构、`cap` 的衰减运算、分配器、页表算法、格式化输出 | 毫秒级 |
| **L2 端到端** | QEMU `-nographic` + 串口匹配 | 启动、trap、调度、系统调用路径 | 秒级 |
| **L3 真实程序** | QEMU | 自写 POSIX 测试套件 → 静态 busybox | 分钟级 |

**L1 的必要性**：把与内核环境无关的算法（尤其是 C3 的衰减运算）做成可在宿主编译的模块，使其可被快速、确定性地验证。

### S6.2 `make test` 的语义

```
make test  ==  make test-l1 && make test-l2
退出码 != 0 即失败
```

- L1/L2 必须**确定性**：不得依赖时序、随机数、未初始化内存
- 测试不得包含"重试到通过"的逻辑
- 失败输出必须包含**期望值 vs 实际值**，不得只有 `FAILED`

### S6.3 不变式的可验证性要求

**每条不变式必须有对应的自动化验证**，否则该不变式不成立：

| 不变式 | 必须存在的验证 |
|---|---|
| C1 | 源码扫描：无基于身份的授权判断 |
| C2 | 接口审查 + 无"按名查找能力"接口的检查 |
| C3 | ① L1 单元测试：对随机权限集合做派生，断言结果 ⊆ 源集合；② **父链审计**（V3b）：沿来源槽位回溯，断言链上权利单调不增 |
| C4 | 编译期 + 依赖/接口检查：无裸指针跨模块边界 |
| C5 | 审查：POSIX 层无独立权限状态 |
| **C6** | 审查：并发路径不依赖能力做同步；锁协议（S4.6）有登记 |
| **地址空间隔离**（S3.1 的 `vm` 不变式） | L1 穷举：`map` 的**正向**区间检查不可绕过；U=1 的叶 PTE 不可能落在用户窗口之外（ADR-0011） |

### S6.4 验收项及其技术前置

**本表是技术依赖偏序，不含任何时间安排。**

| # | 验收项 | 可演示 | 自动判定 | 技术前置 |
|---|---|---|---|---|
| V0 | 构建与启动 | 串口输出一行 | L2：串口匹配 | — |
| V1 | 内核控制台 | 格式化输出 + `panic` | L1：格式化测试 | V0 |
| V2 | 物理内存 | 页帧分配/回收 | L1：分配器测试 | V1 |
| V3 | 能力表 | 创建/派生/衰减/释放 | **L1：C3 衰减断言** | V2 |
| **V3b** | 能力来源链 | 打印一条派生链的完整回溯 | L1：父链回溯 + 权利单调性断言 | V3 |
| V4 | 虚拟内存 | 页表映射生效 | L2：高地址读写 | V2 |
| V5 | 异常与中断 | 时钟 tick 递增 | L2：tick 断言 | V4 |
| V6 | 执行体与调度 | 两个执行体交替输出 | L2：交错输出匹配 | V5 |
| V7 | 通道 | 两端消息往返 | L2：消息匹配 | V6 |
| V8 | 用户态 | 用户程序 `write`/`exit` | L2：用户输出匹配 | V6 |
| V9 | 内存系统调用 | `brk`/`mmap`/`munmap` | L3：依次申请 **1 / 16 / 128 MiB** 并**逐字节写入后校验**；耗尽时 `mmap`→`ENOMEM`、`brk`→原值 | V8 |
| V10 | 进程 | `fork`/`exec`/`wait`、ELF 加载 | L3：fork+exec 测试 | V9 |
| V11 | 文件系统 | VFS + 只读 initramfs | L3：open/read/close | V10 |
| V12 | 块设备 | virtio-blk + 持久化 | L3：重启后数据仍在 | V11 |
| V13 | 管道与信号 | `pipe`、`SCM_RIGHTS` 能力传递 | L3：管道与 fd 传递测试 | V11 |
| V14 | 最终验收 | **静态 busybox 运行** | L3：`make test` 全绿 | V12、V13 |

**V14 的验收范围界定**（`sh` 及其内建命令）：

| 项 | 状态 |
|---|---|
| `> new`、`touch`、管道 `\|`、内建命令、`for`/`while`/`if` | ✅ |
| `>> file`、`> existing` | ✅（需 `Dir::Write`，ADR-0014） |
| **交互式作业控制**（`fg`/`bg`/`jobs`） | ❌ 范围外 ⇒ **V14 限定非交互 `sh`** |
| `rm -r`、`ln`、`truncate`、`mount` | ❌ 范围外（S5.3 返回 `ENOSYS`）——**验收记录须逐个列出不可用的 applet** |
| `ls -l` 的权限段 | ⚠️ 合成结果，**是"相对于持有者的视图"**（附录 D.2 冲突 1） |

### S6.5 验收记录格式

每个验收项通过后，必须在 `docs/verify/` 下留一份记录：

```
验收项：V#
日期：
可演示项：（实际看到了什么，附原始输出）
自动判定：（命令 + 退出码 + 输出）
未达标但决定接受的项：（+ ADR 编号）
技术债：
```

### S6.6 反自欺条款

- 不得为让测试通过而修改断言（除非 ADR 论证原断言错误）
- 不得以 `-Wno-*`、注释检查、跳过测试的方式绕过 CI
- 每个"改了什么让它过了"的记录，**若超过一行，说明在绕过而非实现**
- 验收必须能在干净检出上复现；不能复现的验收不算通过

---

### S6.7 门禁的归属

**门禁是构建期工具，不是内核代码。** 交付物是 `tools/` 下的脚本，与源码同在版本控制内。

| 门禁 | 归属 | 依据 |
|---|---|---|
| 依赖矩阵比对（`#include` 图 × S3.2） | `lib`（构建脚本） | S3.2 |
| 二进制体检（`__cxa_*` / `.eh_frame` / 未解析符号） | `lib`（构建脚本） | S4.2 |
| **F2 `static_assert` 覆盖率** | 各模块自证 + `lib` 汇总 | S4.7 F2 |
| **C1 关键词扫描**（无身份判断） | `syscall` | C1、S3.5 |
| **C4 禁裸指针跨模块** + **禁 `reinterpret_cast`**（豁免清单制） | `lib`（构建脚本） | C4、S3.3、ADR-0015 |
| **锁序表比对**（`LockLevel::` × `docs/lock-order.md`） | `cap` | S4.6、ADR-0015 |

> **扫描范围**（ADR-0019）：F1 / F2 门禁须**同时**扫描 `src/**/core_*.cpp` 与 `include/**/core_*.hpp`。
> **实现现状**：`tools/gates.py` 目前是**词法级**；F1 的调用图、F4 的完整判定、F11 的长度/深度检查**尚未实现**——脚本会在输出末尾如实列出。

---

## 第 7 章 变更标准

### S7.1 特性准入卡

**任何新特性开工前必须填写。填不出来即不许开工。**

```
特性名称：
所属模块：              （必须是 S3.1 中的模块）
对外接口：              （签名级；若无新接口，写"仅内部"）
依赖的现有接口：
涉及的不变式：          （C1–C6 中哪些）
验收方式：              （L1/L2/L3 各是哪条具体命令）
不允许改动的文件/接口：
失败时的回退点：
```

模板：`docs/adr/templates/feature-admission.md`

### S7.2 串行规则

**同一时间只允许一个工作项处于未完成状态。** 上一个验收项未通过，不得开始下一个。

唯一例外：不涉及接口的新增 L1 单元测试。

### S7.3 Definition of Done

一个特性同时满足以下全部才算完成：

1. CI 全绿（编译 + S4.2 二进制体检 + S3.2 依赖检查）
2. `make test` 从红变绿，且能在**干净检出**上复现
3. 接口已写入 `include/kernel/`，头文件不含实现细节
4. 无新增编译警告
5. 涉及接口变更 → ADR 已写
6. 涉及不变式 → S6.3 要求的验证已存在
7. 若为照抄代码 → ADR 中已标注来源与"待重写"状态

### S7.4 ADR

**必须写 ADR 的情形**：接口变更；标准修订；照抄了外部代码；验收降级；不变式的任何偏离。

存放：`docs/adr/NNNN-标题.md`

```
# NNNN 标题
状态：提议 / 已接受 / 已废弃 / 被取代
日期：

## 背景
## 决策
## 后果
## 被否决的方案
```

### S7.5 接口冻结

接口一经验收即冻结。冻结后变更需要：ADR + 全量回归 + 一个可回退点。

**冻结的判定标准是"该模块的 L1 验证已通过"，与时间无关。**

### S7.6 回退

任何时候必须能回到上一个已验证状态。**禁止出现"系统各部分都改了一半"的状态。**

---

## 附录 A 一页速查

```
1. 同一时间只开一个工作项
2. 没有自动验证的特性不算完成
3. 接口先于实现，接口头文件不含实现细节
4. 能力必须是类型，不能是约定；禁止裸指针跨模块
5. 无环境权威：不存在 root，不存在基于身份的授权
6. 派生只能衰减，永不放大
7. 用户输入一律不可信
8. 所有锁用 RAII，锁有 level，只能向上获取
9. 二进制里不许有 __cxa_* / .eh_frame / libc / 未解析符号
10. 主线永远 make test 全绿，永远能回退
11. 不许为了让测试过而改测试
12. 纯核心里的函数必须能被 static_assert 求值（F2）
13. 效果显式：查询与命令必须可区分（F12）
14. 标准 > 接口 > CI > 代码 > 直觉
```

## 附录 B 决策依据摘要

| 决策 | 依据 |
|---|---|
| **纯宏内核** | 单人项目的范围控制优先；"微内核就绪"是无法被 `make test` 验证的架构承诺；宏内核下类型级强制已经兑现能力的两个卖点（权限、生命周期） |
| **能力为核心抽象** | 一门机制消灭两类问题（权限绕过、资源生命周期）；且"派生只能衰减"是可被 L1 测试验证的不变式 |
| **最小可用能力集** | 由 V0–V14 与 S5.3 反推；9 个对象类型（7 带权利 + 2 无权利）、**26** 个专属权利 + 2 个通用权利（ADR-0006、ADR-0014） |
| **能力不做撤销** | 撤销会引入间接层，摧毁 C3 的简洁性；列为范围外 |
| **riscv64 + QEMU** | 特权规范是可通读的单一文档；OpenSBI 免除 M 模式；QEMU `virt` 设备固定且提供设备树 |
| **C++** | 抽象基类提供模块接缝；RAII 消除错误路径漏放锁；模板可承载能力的类型强制 |
| **POSIX 作为视图** | 保住 `busybox` 这一客观验收标准，同时不牺牲内部架构的原创性 |
| **函数式代码风格** | 与 C1 **同构**——「效果必须显式获取」在授权层是能力、在代码层是参数；且纯粹性可由 `static_assert` **机器证明**（ADR-0007） |
| **C++20 / clang / lld** | 由已设计用法反推的最小标准版本；Apple clang **实测无 RISC-V 后端**；工具链经实测锁定（ADR-0008） |

## 附录 C 术语

| 术语 | 含义 |
|---|---|
| **能力** | 不可伪造、可传递、只能衰减的引用；持有它即拥有对某对象做某事的权力 |
| **衰减** | 派生时减少权限集合的运算，结果永远是源的子集 |
| **通用权利** | 描述"这份能力本身能怎么动"的权利，与对象类型无关（`Duplicate`、`Transfer`） |
| **专属权利** | 描述"能对对象做什么"的权利，每个对象类型各自定义 |
| **纯核心** | 不含副作用、可被 `static_assert` 求值的代码；位于 `src/<模块>/core_*.cpp`（F1、F2） |
| **副作用外壳** | 只做效果的薄层；全部计算与决策下沉到纯核心（F1） |
| **机制模块** | 只提供通用机制、不含策略的模块（`arch`/`cap`/`vm`/`tcb`/`ipc`） |
| **策略模块** | 决定"怎么做"的模块（`sched`/`dev`/`fs`/`proc`/`syscall`） |
| **环境权威** | 不依赖显式授予、仅凭身份或全局名字即可获得的权力 |
| **视图** | 对同一底层语义的另一种呈现（POSIX 是能力的视图） |
| **工作项** | 一个可独立验收的最小变更单元 |
| **L1/L2/L3** | 宿主单元测试 / QEMU 端到端 / 真实程序三层验证 |

---

## 附录 D 能力化对模块的影响

> **效力分级**（见 ADR-0005）：**D.1 / D.2 / D.3 为规范性**，模块实现必须满足；**D.0 / D.4 / D.5 为说明性与建议性**，无强制力（不按 D.4 的顺序做不构成违规）。

### D.0 变化的两个方向

能力化不是"加一层权限检查"。它改变两件事：

1. **对象模型**：内核对象不再由「整数句柄 + 全局表」标识，而是「对象头 + 引用计数 + 权利基线」
2. **授权流**：模块之间传递的不是「指针 + 隐式权限」，而是「能力 + 显式权利集合」

### D.1 逐模块义务

| 模块 | 必须做的改动 | 更契合的设计 |
|---|---|---|
| `lib` | 新增 `Cap<T,Rights>`、`Rights` 集合运算（只允许取子集与求交）、能力的所有权类型 | 把权利做成**模板参数**，使"放大"在编译期不可能，而不是运行期检查——这是 C4 的最强形态 |
| `arch` | 几乎不变。页表操作不再直接暴露给上层，仅作为机制供 `vm` 使用 | 保持 `arch` 中不出现任何"对象"概念。`arch` ✗ `cap` 由依赖矩阵强制 |
| `cap` | 从零新建：对象头、能力空间、派生/衰减、引用计数生命周期 | ① 对象类型**注册表**（`TypeOps` vtable），使 `cap` 不必依赖具体类型；② 句柄带**代数（generation）** |
| `vm` | 物理页帧成为能力对象；**地址空间无权利**（持有即全权，见 S3.7.3） | 把"内存"重述为**帧能力的映射**：`mmap` = 把一个帧能力映射进你的地址空间；只读共享 = 只交出 `Read` 权利 |
| `tcb` | 执行体成为能力对象；**v1 的 `Thread` 无权利且不向用户授予**（见 S3.7.3） | 消灭"枚举 tid 就能 kill"：将来暴露线程时，`Cap<Thread, Signal>` 与 `Cap<Thread, SetSched>` 应是两种不同权力 |
| `ipc` | 通道成为能力对象；消息可携带能力 | **端点权力分离**：`Cap<Channel, Send>` 与 `Cap<Channel, Recv>` 分开，"只能发不能收"由类型表达 |
| `sched` | 调度参数成为受能力保护的操作 | **内核自己也是能力持有者**，不是上帝视角；调度器接受的是能力的借用 |
| `dev` | 设备能力按操作类型分离，取代 `ioctl` 的万能口子 | 把**策略从驱动里赶出去**：驱动只做硬件与协议；DMA 缓冲区用帧能力而非裸地址表达 |
| `fs` | `Dir`/`File` 成为能力对象（**`Inode` 不做用户可见类型**）；路径解析 = 能力图遍历 | **目录权利六拆分**：`Lookup`/`Read`/`Create`/`Unlink`/`RenameSource`/`RenameTarget`，比 POSIX 的 rwx 更精确（见 S3.7.2） |
| `proc` | 进程 = 地址空间能力 + 能力空间 + 线程能力的组合 | `fork`/`exec` 支持**显式衰减**：子进程只拿到父进程交出的能力（POSIX 的"继承全部"作为参数的一个取值） |
| `syscall` | 每个调用变为三段式：校验用户指针 → 查能力并衰减 → 转发。**不得有第四段** | **权利需求表**：syscall 表的每一项声明"需要哪些权利"，授权策略从此是一张可审查的表，而非散落的 `if` |
| `user` | POSIX 视图：路径遍历、fd 别名 | **引导时的初始能力分配**成为全局策略的根，必须显式、简短、可审查 |

### D.2 三处与 POSIX 的真实冲突

#### 冲突 1：`chmod` 没有对应物，且 `stat` 的 `st_mode` 必须合成

- POSIX 把权限存为**文件的属性**；能力模型把权限存在**引用上**。
- 推论：「这个文件的权限是什么」在能力模型里**没有良好定义**——不同持有者看到的权利不同。
- 因此 `stat()` 的 `st_mode` 必须**合成**：由持有者当前持有的权利反推一个合理的 mode。
- 结果是：**`ls -l` 的输出变成"相对于你自己的视图"**。这在能力系统里是正确的语义，但与 POSIX 用户的预期不同。

**已决定**（ADR-0013 §1.6）：

- `chmod` / `chown` / `seteuid` 等改变身份的调用 → **`EPERM`**（"这个模型里没有对应权力"比"未实现"更诚实）
- `st_mode` 的合成规则：**类型来自对象、权限段来自持有者当前持有的权利、group/other 恒 0**
- **`ls -l` 纳入 V14**，但"输出是**相对于持有者的视图**"必须写进 V14 的验收记录

#### 冲突 2：`mprotect` 允许放宽权限，而 C3 禁止放大

- POSIX 允许把映射改为只读后再改回可写——这是**权限放大**。
- **解法（不违反 C3）**：映射的权利基线归属于**地址空间对象**，而不是进程持有的能力。`mprotect` 是在该基线上重新派生；**进程对地址空间持有的能力不因 `mprotect` 而放大**。
- 必须写进 `vm` 的接口约定。

**已决定**：`mprotect` **已作为必需调用补入 S5.3**（ADR-0013 §1.2）——本条的规范性义务因此**有了对应调用**。

#### 冲突 3：全局命名空间 vs 每进程命名空间

- POSIX 的 `mount` 是全局的，因此需要特权。
- 在「路径 = 能力图遍历」且每个进程持有自己的根能力的模型下，**`mount` 只影响你自己的命名空间，因此不需要特权**。

**这条消除了一个传统的特权操作。**

**已决定**：`mount` / `umount` **明确登记为范围外**（S5.3 返回 `ENOSYS`，ADR-0013 §1.6）⇒ **本条自 v2 起适用**。v1 不实现 `mount`，因此"消除特权操作"这一收益在 v1 不体现，但结论保留供 v2 使用。

### D.3 跨模块的横向改动

1. **授权策略集中到两处**：`syscall` 的权利需求表 + 引导时的初始能力分配。两处都可审查；**其余任何地方不得出现授权判断**（C1）。
   > **措辞限定**（ADR-0016）：本条的"授权判断"指**授权策略**（哪些操作需要哪些权利）。**机制校验**——模块拿着能力检查它是否满足自己的不变量（如 `dev` 校验 `Cap<Frame>` 是否 `permits(Write)`）——**由各模块自负**，不受本条限制。
2. **对象类型注册表**：`cap` 通过注册的 `TypeOps` 支持任意对象类型而不依赖它们，从而保持 S3.2 的依赖矩阵
3. **句柄代数**：句柄 = （索引, 代数），消灭陈旧句柄
4. **最小授权单元**：每个对象类型把权利拆到不可再分（通道分收发、目录分查找/读/建/删/改名来源/改名目标、设备按操作分）
5. **内核自己也是能力持有者**：不存在"内核代码天然有权"；内核持有的能力同样需要声明
6. **能力的来源可追溯**：每次把能力安装进槽位时记录来源槽位（S3.7.5）。**可验收**：L1 测试构造 A→B→C 的派生链，断言沿父链回溯得到 C→B→A，且链上权利单调不增（**V3b**）

### D.4 优先顺序

排序依据：契合度 × 成本 × 对不变式的支撑。

| 优先级 | 改动 | 理由 |
|---|---|---|
| **高** | 目录权利拆分 | 零语义代价；让 POSIX 的 rwx 有精确对应，且比它更细 |
| **高** | syscall 权利需求表 | 把授权策略变成一张可审查的表，直接支撑 C1 |
| **高** | 句柄代数 | 纯机制，消灭一整类陈旧句柄 bug |
| 中 | 帧能力化的内存 | 让 `mmap` 与共享内存落在能力语义上；须先解决冲突 2 |
| 中 | 端点权力分离 | 与通道同步实现 |
| 中 | `st_mode` 合成规则 | 必须解决，否则 V14 的 `ls -l` 无法验收 |
| 低 | 驱动拆分与 DMA 能力化 | 契合度高但成本大；v1 只做接口预留 |

### D.5 一个额外收益

C1（无环境权威）与 S4.4（用户输入不可信）在能力化之后**部分重合**：

用户传入的句柄先被翻译为能力，**翻译失败即拒绝**——这本身就是一道校验。两套机制不是重复，而是互相加固。

> 注意：这**不减少** S4.4 的要求。用户指针与长度仍须独立校验。
---

## 附录 E 常用场景代码样式

> **效力分级**（依 ADR-0005）：**本附录全部为说明性**，无强制力。规范性规则在 **S4.7**。本附录只回答一个问题：**这些规则在真实场景里长什么样。**

### E.0 使用说明

- 每个场景给一组 `✗ 不要这样` / `✓ 要这样`
- 代码用本项目自己的 `lib` 类型（`Result` / `Span` / `Optional` / `Owned` / `Borrowed`），不是 STL
- 标注该场景对应哪条规则

---

### E.1 纯计算：地址分解（F1、F2）

```cpp
// ✗ 位运算散落在有副作用的外壳里，无法在编译期验证
uint64_t walk(uint64_t va, uint64_t* root) {
    uint16_t vpn2 = (va >> 30) & 0x1FF;   // 混在遍历逻辑内部
    ...
}

// ✓ src/vm/core_vaddr.cpp：纯、constexpr，并被 static_assert 证明
namespace kernel::vm {
struct Vaddr { uint16_t vpn2, vpn1, vpn0, offset; };

constexpr Vaddr decompose(uint64_t va) noexcept {
    return { uint16_t((va >> 30) & 0x1FF), uint16_t((va >> 21) & 0x1FF),
             uint16_t((va >> 12) & 0x1FF), uint16_t(va & 0xFFF) };
}
static_assert(decompose(0x0000'0000'8020'0000ull).vpn2 == 2);
}
```

**要点**：这段代码能在 L1 hosted 里直接跑，**不需要 QEMU**——这正是 L1 覆盖率得以扩大的原因。

---

### E.2 权利代数：C3 单调衰减的 `static_assert` 形态（F2、F13）

```cpp
// 权利按对象类型索引，不用全局 Right 枚举（ADR-0010）
namespace kernel::fs {
struct File {
    enum class R : uint16_t { Read=1, Write=2, Seek=4, Truncate=8, GetAttr=16, Execute=32 };
    struct Spec { uint16_t mask; };                    // 本类型专属权利集（值，可作 NTTP）

    // ① 集合字面量：只在所属模块内声明。这是"造"集合的唯一地方。
    static constexpr Spec only(R r) noexcept        { return Spec{ uint16_t(r) }; }
    static constexpr Spec any_of(Spec a, Spec b) noexcept
        { return Spec{ uint16_t(a.mask | b.mask) }; }

    // ② 能力代数：对外只暴露 intersect（只会变小）。**没有任何 operator|**
    static constexpr Spec intersect(Spec a, Spec b) noexcept
        { return Spec{ uint16_t(a.mask & b.mask) }; }
    static constexpr bool permits(Spec s, R r) noexcept
        { return (s.mask & uint16_t(r)) != 0; }
    static constexpr Spec full() noexcept;
};
}

constexpr auto ro = fs::File::intersect(fs::File::full(), fs::File::only(fs::File::R::Read));
static_assert( fs::File::permits(ro, fs::File::R::Read));
static_assert(!fs::File::permits(ro, fs::File::R::Write));   // 派生永远造不出源没有的权力
```

**要点**：

- 这就是 **C3 与验收项 V3b 的最小形态**——不变式不需要等到运行期才被检验
- **C3 在类型层面成立**：`Spec` 上**没有 `operator|`**，所以"放大"这个表达式根本写不出来
- `any_of` 是**模块内的具名构造器**（唯一能造集合的地方）。**跨模块使用 `any_of` 由 CI 关键词扫描禁止**——这是本附录唯一需要靠扫描而非类型系统守住的一条

---

### E.3 错误处理：`Result` 链（F5、F9）

```cpp
// ✗ 错误码 + 输出参数：调用方必须记得检查；失败路径靠 goto 收拾
int  lookup(Dir dir, Str name, File* out);
if (lookup(dir, name, &f) != 0) { goto fail; }

// ✓ 值到值：没有输出参数，失败是返回值的一部分
Result<Cap<File>, Err> open_for_write(Dir dir, Str name) {
    return lookup(dir, name)
        .and_then([](Cap<Inode> ino) { return ino.open(OpenMode::ReadWrite); })
        .and_then([](Cap<File>  f)   { return f.require(Right::Write); });
}
```

---

### E.4 和类型：非法状态不可表示（F3、F13）

```cpp
// ✗ 三个可空字段 + 一个 bool：非法组合可以被构造出来
struct Handle { bool is_file; File* f; Dir* d; Channel* c; };

// ✓ 手写 tagged union（S4.1 不含 <variant>）
struct Handle {
    enum class Kind : uint8_t { File, Dir, Channel };
    Kind kind;
    union { Cap<File> file; Cap<Dir> dir; Cap<Channel> chan; };
};

constexpr bool is_readable(Handle const& h) noexcept {   // 判别是纯的
    return h.kind != Handle::Kind::Dir;
}
```

---

### E.5 状态机：纯转移函数（F2、F13）

```cpp
// ✗ 转移散在多个成员函数里，状态图只能靠读代码还原
void Task::schedule() { if (state == Ready) state = Running; ... }

// ✓ 转移是一张纯函数表
enum class TaskState : uint8_t { Created, Ready, Running, Blocked, Dead };
enum class Event     : uint8_t { Schedule, Block, Wake, Exit };

constexpr TaskState transition(TaskState s, Event e) noexcept {
    switch (s) {
    case TaskState::Ready:   return e == Event::Schedule ? TaskState::Running : s;
    case TaskState::Running: return e == Event::Block ? TaskState::Blocked
                                  : e == Event::Exit  ? TaskState::Dead    : s;
    default:                 return s;
    }
}
static_assert(transition(TaskState::Ready, Event::Schedule) == TaskState::Running);
static_assert(transition(TaskState::Dead,  Event::Schedule) == TaskState::Dead);  // 终态吸收
```

**要点**：`sched` 模块只负责**按表执行**；状态图的正确性由编译期穷举保证。

---

### E.6 策略注入：模板而非虚函数（F7）

```cpp
// ✗ 运行期多态 + 堆分配：调度策略不该付这个代价
struct Scheduler { virtual Task* pick() = 0; };

// ✓ 编译期策略，零开销；且决策部分是纯的，可单独测
struct RoundRobin { uint32_t cursor; constexpr uint32_t next(uint32_t n) noexcept { return (cursor + 1) % n; } };
struct Priority   { /* ... */ };

template <class Policy>
struct Scheduler {
    Policy policy;
    Task* pick(Span<Task*> ready) noexcept { return ready[policy.next(ready.size())]; }
};
```

**要点**：运行期多态**只留给能力接缝**（`Cap<T>` 背后的纯接口，S3.3）。

---

### E.7 不可变值类型：构建即冻结（F3）

```cpp
// ✗ setter：任何持有者都能在任意时刻改，状态来源无法追溯
struct MountOpts { bool readonly; bool noexec; void set_readonly(bool v); };

// ✓ 构造即冻结；要改就造一个新的
struct MountOpts { bool readonly; bool noexec; };

constexpr MountOpts ro_only{ .readonly = true, .noexec = true };
constexpr MountOpts with_exec(MountOpts o) noexcept { return { o.readonly, false }; }
static_assert(with_exec(ro_only).noexec == false);
```

**要点**："要改就造新的"使得**所有变更点都是显式的**——这正是 F4 想达到的效果。

---

### E.8 副作用外壳：syscall 三段式（F1、F11、F12）

```cpp
// ✓ 外壳薄到可以一眼看完：校验 → 能力查找与衰减 → 转发
Result<int64_t, Err> sys_openat(UserPtr<char const> path, int flags) {
    auto name = copy_from_user_str(path);                      // ① 校验用户指针（S4.4）
    if (!name) return name.error();                            //    提前返回（F11）

    auto dir = current()->caps.lookup<Dir>(AT_FDCWD);          // ② 查能力
    if (!dir) return dir.error();
    if (!cap::permits(dir->rights(), Right::Lookup))           //    衰减与前置关系（S3.7.4）
        return Err::Acces;

    return fs::open(*dir, *name, flags);                       // ③ 转发
}
```

**要点**：外壳里**没有一行位运算或算法**——全部决策已在 `core` 里做完。

---

### E.9 视图：`Span` 替代"指针 + 长度"（F10）

```cpp
// ✗ 两个参数必须成对传递；长度传错了编译器不知道
void copy_out(char* dst, size_t n);

// ✓ 一个值；指针与长度不可分离
void copy_out(Span<char> dst) noexcept;
static_assert(sizeof(Span<char>) == 16);
```

---

### E.10 RAII 与锁：只在副作用外壳内（S4.6、F1）

```cpp
// ✗ 手工配对：错误路径上必然漏放
spin_lock(&l); if (bad) return Err::Bad; spin_unlock(&l);

// ✓ guard：析构即放锁；且锁有 level，只能向上获取
auto guard = SpinLockGuard{ g_lock_table, LockLevel::Mm };
```

**要点**：**纯核心内不出现锁**——因为纯核心不共享可变状态。这是 F1 与 S4.6 的交点。

---

### E.11 硬件访问：`volatile` 只出现在 `arch/`（F1、F12）

```cpp
// ✗ volatile 泄漏到上层，谁都可能直接读寄存器
extern volatile uint8_t* uart;

// ✓ 效果封装在一个模块里；纯判定下沉到 core
namespace kernel::arch {
void uart_putc(char c) noexcept;                                        // 效果显式
constexpr bool uart_ready(uint8_t lsr) noexcept { return lsr & 0x20; }  // 纯判定
static_assert(uart_ready(0x20));
}
```

---

### E.12 编译期表：syscall 权利需求表（F13、S3.7.4）

```cpp
// ✓ 授权策略是一张 constexpr 表（附录 D.1：授权策略集中到两处之一）
// 权利按对象类型索引：**没有全局 Right 枚举**（ADR-0010）
struct Entry {
    enum class Route : uint8_t { Path, Fd, Deny, Unknown };
    Route    route;
    unsigned object;        // 对象类型 id
    uint32_t spec;          // 该对象类型专属权利的掩码
};

constexpr Entry entry_of(Syscall n) noexcept {
    switch (n) {
    case Syscall::Openat: return { Entry::Route::Path,    Object::Dir,  Dir::only(Dir::R::Lookup).mask };
    case Syscall::Unlink: return { Entry::Route::Path,    Object::Dir,  Dir::only(Dir::R::Unlink).mask };
    case Syscall::Read:   return { Entry::Route::Fd,      Object::File, File::only(File::R::Read).mask  };
    case Syscall::Mount:  return { Entry::Route::Deny,    Object::None, 0 };   // 范围外（S5.3）
    default:              return { Entry::Route::Unknown, Object::None, 0 };
    }
}
static_assert(entry_of(Syscall::Unlink).route == Entry::Route::Path);   // 前置关系由表驱动
```

**要点**：

- S3.7.4 的前置关系**不需要散落的 `if`**——它在表里
- `Route` 是**三态以上**的：`Path`（路径类，权利来自目录能力）/ `Fd`（fd 多态类，权利取决于运行期对象类型）/ `Deny`（范围外，返回 `EPERM`）/ `Unknown`（返回 `ENOSYS`）。用 `bool needs_lookup` 表达不了这个

---

### E.13 迭代优先、递归有界（F6）

```cpp
// ✗ 无界递归：深度取决于输入
Node* find(Node* n) { return n->next ? find(n->next) : n; }

// ✓ 迭代
Node* find(Node* n) noexcept { while (n->next) n = n->next; return n; }

// ✓ 若必须递归（如固定三级页表），深度在常量里可见
constexpr unsigned PageTableLevels = 3;
```

---

### E.14 所有权与能力传递（C4、F10）

```cpp
// ✗ 裸指针 + 未定义的所有权：谁负责释放？
File* get();

// ✓ 所有权在类型里；跨模块传递用能力类型
Owned<Cap<File>>    take_file(Handle h);          // 转移所有权
Borrowed<Cap<File>> peek_file(Handle const& h);   // 借用，不转移
```

---

### E.15 场景 → 规则速查

| 场景 | 主要规则 | 验收层 |
|---|---|---|
| 纯算法（地址、位域、编解码） | F1、F2、F13 | **L1**（无需 QEMU） |
| 权利与授权判定 | F2、F13 | **L1** + V3b |
| 状态机与协议 | F2、F5 | **L1** |
| 错误传播 | F5、F9、F11 | L1 |
| 内存与所有权 | F10、C4 | L1 + L2 |
| 锁与并发 | S4.6、F1 | L2 |
| 硬件访问 | F1、F12 | L2 |
| 设备与文件系统外壳 | F1、F11、F12 | L2 + L3 |
| syscall 实现 | F1、F5、F11、F12 | L2 + L3 |
