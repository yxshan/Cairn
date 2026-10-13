# 非 Unix 传统的操作系统设计思想谱系

> **文档性质**：决策输入材料，不是百科。目的只有一个——在你动手写 C++/RISC-V 内核之前，把「除了『一切皆文件』还有什么」这个问题变成一张可筛选的清单。
> **版本**：v1.0（2026-10-11）
> **适用对象**：v1 计划做 Linux ABI 兼容宏内核、以静态 busybox 为验收标准的单人项目（见 [OS制作标准.md](../OS制作标准.md) 的 S1.2/S5.3）
> **配套**：[开源操作系统学习选择调研.md](开源操作系统学习选择调研.md)。
> **注**：原《OS内核自研路线图》已被 [OS制作标准.md](../OS制作标准.md) 取代并删除——其技术结论已并入标准的模块划分与验收项（见 [README](../README.md) 第四节）。

---

## 0. 证据分级与本文的自我约束

你的硬性要求是「只信一手来源」。为了不把「我搜到过一个链接」伪装成「我读过这篇论文」，每条来源都带一个可信度标记：

| 标记 | 含义 |
|---|---|
| **【读原文】** | 我实际抓取并阅读了论文/文档正文，引文可在原文中核对 |
| **【已核实存在】** | 我实际访问了该页面并确认内容与所述一致（官方文档、项目页、论文摘要页） |
| **【仅索引确认】** | 从检索索引确认论文存在（标题/作者/会议/DOI 一致），但正文 PDF 因字体编码损坏或站点不可达未能抓取成功 |
| **【未找到一手来源】** | 检索后仍未定位到可信一手材料，本文不为其编造链接 |

关于第二条约束：本文中凡是写「未找到明确的问题消解论证」的条目，都是我真的没在检索到的一手材料里找到该论证，不是省略。二手材料（博客、维基、媒体文章）只在明确标注「二手观察」时出现，且不承担任何关键结论。

**一处能力限制的自我披露**：EROS、L4、Hydra 等几篇 PDF 使用了内嵌子集字体且无 ToUnicode 映射，本机的 PDF 文本提取（自写 zlib+内容流解析器、Swift/PDFKit）都只能得到乱码，而沙箱不允许安装 `pypdf` 一类的库。这类条目我退回到官方摘要页/会议页取摘要原文，因此标记为【已核实存在】而非【读原文】。凡此类处我都明确说明引文来自摘要而非正文。

---

## 第 X 节 判断标准：什么是真思想，什么只是重新命名

这一节放在正文之前，因为它是全文唯一真正有用的东西。清单会过时，判断标准不会。

### X.1 一个没有论文的问题：「一切皆 X」本身不是论证

Plan 9 之后，几乎每个系统都宣称自己「一切皆 X」：一切皆对象（Mach）、一切皆文件（Plan 9）、一切皆端口（QNX 变体）、一切皆 URL（Web OS）、一切皆能力（KeyKOS 系）、一切皆日志（LFS 系）、一切皆 actor（Singularity 变体）。**「一切皆 X」是一个语法位置，不是一个设计决策。** 任何名词填进去都合法，因此它零信息量。

真正的设计决策藏在后面：**填进去之后，原来那类问题去哪了？**

### X.2 判据一：柯克霍夫式判据——抽象是否携带策略

Exokernel 论文给出了这场争论里最锋利的一句话（原文：【读原文】，ASPLOS '95 正文）：

> "An exokernel takes the elimination of policy one step further by removing *mechanism* where ever possible. This process is motivated by the insight that **mechanism is policy, albeit with one less layer of indirection**."
>
> —— Engler, Kaashoek, O'Toole Jr., *Exokernel: An Operating System Architecture for Application-Level Resource Management*, ASPLOS 1995
> 原文：<https://pdos.csail.mit.edu/6.828/2008/readings/engler95exokernel.pdf>

它的配套论证是分布式的（散见正文对 Aegis/ExOS 的设计说明，及 B.1 节）：**所有位于应用与硬件之间的通用抽象都是对未来的投机**——内核不知道下一年应用要用什么，因此任何它替应用做的选择都是猜测，而猜测一旦固化进 ABI 就无法撤回。

这条判据的可操作形式是：**问一句「这个抽象替调用者做了哪些决定？」** 如果答案是「它决定了调度顺序、决定了缓存策略、决定了错误语义、决定了生命周期」——那它就是策略，它的存在会让另一类应用永远无法高效表达自己。**被消灭的复杂度 = 那些「应用知道怎么做更好但没权限做」的情形。**

Exokernel 论文对目标问题域的表述同样直接（【读原文】）：

> "Applications know better than operating systems what the goal of their resource management decisions should be and therefore, they should be given as much control as possible over..."

### X.3 判据二：问题消解 vs 问题重命名

这条判据是我从「找得到 / 找不到论证」这个经验事实里抽出来的，不是任何论文的原话（诚实标注）。

**问题消解**：新模型让某类 bug 在类型上不可能出现，而不只是更难出现。

- Capability 消灭的是 **confused deputy** 与 **TOCTOU 授权窗口**：授权凭证本身是引用，无法伪造、无法猜测、无法在检查与使用之间被替换。Levy 1984 年的《Capability-Based Computer Systems》是这一传统的系统化整理（【仅索引确认】[ScienceDirect 书目页](https://www.sciencedirect.com/book/monograph/9780932376220/capability-based-computer-systems)）。
- Orthogonal persistence 消灭的是 **「存储边界处的编程模型突变」**。EROS 论文摘要原话（【已核实存在】，引文来自 USENIX 官方摘要页，正文 PDF 未能抓取）：文件系统在寻址模型与一致性语义上都与内存不同，导致**存储边界处发生编程模型切换**；内存是单一平坦页空间、耐久性是全有或全无，而文件内容的耐久性是「实现、缓存与时序的复杂函数」，崩溃后各文件可能各自完好但整体不一致。单级存储**消灭**的正是这一整类「文件系统一致性」bug。
  <https://www.usenix.org/conference/2002-usenix-annual-technical-conference/design-evolution-eros-single-level-store>
- 语言即边界（Singularity SIP / Theseus）消灭的是 **地址空间隔离本身的性能税**，代价是把「隔离」的举证责任从 MMU 转移给类型系统。

**问题重命名**：新模型只是把同一类 bug 换了个位置，或换了套术语。

自我检验办法：**问「如果我实现了 X，我原来会写的那段容易出 bug 的代码，是消失了，还是被搬到了别处？」** 搬走不算消解——搬进 libOS 是搬走，搬进用户态守护进程也是搬走。Exokernel 的诚实之处在于它承认这一点：它把抽象整个交给应用，因此「内核 bug」确实减少了，但**整个系统的抽象复杂度没有减少，只是不再由内核统一承担**。这也是它没赢的原因之一（见 B.1）。

### X.4 判据三：微观内核性能史——一个关于「优化 vs 替代」的完整案例

这段历史是 X.2 判据的经验验证，值得单独讲清，因为它是唯一一个「论证被完整执行、结果可测量」的案例。

1. **第一次微内核**（Mach，CMU 1986）：把 Unix 拆成用户态服务器，IPC 成为一切操作的必经路径。结果：IPC 开销成为众矢之的，「微内核天生慢」成为共识。Mach 论文：《MACH: A New Kernel Foundation for UNIX Development》，Accetta 等，USENIX Summer 1986（【已核实存在】[PDF 副本](https://pdfs.semanticscholar.org/c2fb/bdd11f1c96d06146a9496bee96697d587d81.pdf)）。
2. **反驳论证**（Liedtke，SOSP 1993）：性能问题来自**实现**而非架构。论文标题即论点：《Improving IPC by Kernel Design》，ACM SOSP 1993，DOI [10.1145/168619.168633](https://dl.acm.org/doi/abs/10.1145/168619.168633)（【仅索引确认】）。
3. **判决实验**（Härtig, Hohmuth, Liedtke, Schönberg, Wolter，SOSP 1997）：《The performance of micro-kernel-based systems》——把 Linux 作为 L4 上的用户态服务器跑，测量结果与原生 Linux 可比，「微内核慢」的经验命题被实验推翻（【仅索引确认】，DBLP SOSP 1997 收录页 <http://sigmod.org/publications/dblp/db/conf/sosp/sosp97.html>）。
4. **制度化结论**（seL4，SOSP 2009 起）：IPC 快不再是卖点，**可验证性**成为卖点。这标志争论从「性能」转向「正确性」。

**这条历史教给设计者的是**：当有人说「抽象 A 慢，所以要用抽象 B」时，先分清他反对的是 A 的**语义**还是 A 的**某个实现**。Exokernel 反对的是语义（抽象本身是投机），L4 反对的是实现（Mach 的 IPC 路径写坏了），两者常被混为一谈。**你的 v1 也应该只在这个层面上做决策：反对语义要写 ADR，反对实现只要换代码。**

### X.5 判据四：Plan 9 对 Unix 的批评原文

一手原文（【读原文】，*Plan 9 from Bell Labs*，Pike 等，Computing Systems Vol.8 #3, 1995, pp.221-254；文本抓取自 9p.io 官方存档 9.pdf）：

> "First, the operating system they run, UNIX, is itself an old time-sharing system and **has had trouble adapting to ideas born after it**. Graphics and networking were added to UNIX well into its lifetime and **remain poorly integrated and difficult to administer**."
>
> "**The problems with UNIX were too deep to fix**, but some of its ideas could be brought along. The best was its use of the file system to coordinate naming of and access to resources, even those, such as devices, not traditionally treated as files."

同一位第一作者 1993 年的姊妹论文给出了「更彻底」的准确含义（【读原文】，*The Use of Name Spaces in Plan 9*，OSR Vol.27 #2, April 1993, pp.72-76；抓取自官方文档存档）：

> "**The integration of devices into the hierarchical file system was the best idea in UNIX. Plan 9 pushes the concepts much further** and shows that file systems, when used inventively, have plenty of scope for productive research."

同文并给出该论文自陈的边界（这一点比吹捧更有价值，原文同处）：

> "Nonetheless there are some operations in Plan 9 that are **not mapped into file I/O**. An example is **process creation**... Therefore new processes on Plan 9 are created by fairly conventional rfork and exec system calls"
>
> "**Shared memory is another resource not adequately represented by a file name space.**"

**这条批评的真正内容不是「文件比对象好」，而是「抽象的边界应当被推到极限，并且诚实地承认推不到的地方」。** 判断一个新 OS 抽象真假的最后一条判据就在这里：**它的作者有没有划出自己的反例边界？** 一个自称「一切皆 X」却举不出反例的设计，通常是没想清楚。

---

## 1. A 族：抽象模型的替代（「什么是一切」）

### A.1 Plan 9 / Inferno——比 Unix 更彻底的「一切皆文件」

- **核心命题**：一切资源皆分层文件；内核只做一件事——把来自不同文件服务器的层次拼接成**每进程私有的命名空间**。
- **消解了什么复杂度/bug**：
  1. **全局命名空间的耦合**。没有全局挂载表，`bind`/`mount` 只改本进程的视图，因此「装了个东西把系统搞崩」在类型上不存在。
  2. **设备/网络/图形各自为政的特殊接口**。`/net/tcp/clone`、`/proc/*/ctl`、`/dev/bitblt` 全部是文件，普通命令即可操作（8½ 窗口系统可以递归跑在自己的窗口里）。原文：「the command `cat /proc/*/status` is a crude form of the ps command」。
  3. **跨机边界的特殊性**：9P 使「本地文件」与「网络文件」在内核里没有分叉，`import` 把远端命名空间接进本地，因此「分布式」不是一个需要专门抽象的维度。
- **代表实现**：Plan 9（1987 起，Bell Labs；第四版 2002 年以 GPL 开源；仍活着）→ Inferno（Vita Nuova，1997；现由 [Inferno 社区](https://www.vitanuova.com/inferno/) 维护，边缘存活）→ 9P 协议由 Linux v9fs、QEMU virtfs、WSL2 的 `\\wsl$`、Plan 9 from User Space（9fans 的 plan9port）继承使用，**这是它真正活得最久的部分**。
- **一手来源**：
  - 【读原文】R. Pike, D. Presotto, S. Dorward, B. Flandrena, K. Thompson, H. Trickey, P. Winterbottom, *Plan 9 from Bell Labs*, Computing Systems 8(3), 1995。官方存档：<https://9p.io/sys/doc/9.pdf>
  - 【读原文】R. Pike, D. Presotto, K. Thompson, H. Trickey, P. Winterbottom, *The Use of Name Spaces in Plan 9*, ACM OSR 27(2), 1993, pp.72–76：<http://doc.cat-v.org/plan_9/4th_edition/papers/names>
  - 【已核实存在】9P 协议手册（`intro(5)` 等）：<http://man.cat-v.org/plan_9/>
- **反面论证**：它没赢是因为**它把 Unix 的生态位全让了出去**——论文自己写「it is not Unix-compatible」，而 1990s 的胜负手是能否跑现成软件；Plan 9 的答案（POSIX 模拟环境）是「系统的死水」（"a backwater of the system"，原文语），于是既没拿到 Unix 的应用，也没能说服别人为一个更优雅但没有软件的系统重写世界。
- **单人一年可实现性**：**中**。9P 协议本身很小（17 种消息类型，官方文档完整），一个只读 9P 客户端 + 每进程 namespace + `bind`/`mount` 语义，对单人完全可控；难的不是协议而是**让现成程序用起来**（这需要 POSIX 层，而 POSIX 层的 fd 恰好也是小整数，与 Plan 9 的 fd 概念同构，这一点是意外之喜）。

### A.2 单级存储 / 正交持久性（single-level store, orthogonal persistence）

- **核心命题**：一切可寻址对象都在同一个持久地址空间里；内核只做「分配、寻址、事务化提交」，**没有文件与内存之分**。
- **消解了什么复杂度/bug**：**存储边界处的编程模型切换**以及**文件系统一致性这一整类问题**。EROS 论文摘要的表述可以直接当判据用：文件系统的寻址模型与一致性语义都与内存不同，导致存储边界处编程模型突变；内存的耐久性是「全有或全无」，而文件的耐久性是「实现、缓存与时序的复杂函数」；文件系统**没有全局一致性模型**，崩溃后文件可能各自完好但整体不一致。单级存储把「事务化更新机制」下沉到内存系统本身，于是「崩溃一致性」从每个应用的义务变成一个系统不变式。（【已核实存在】，引文来自 USENIX 官方摘要，非正文）
- **代表实现**：
  - KeyKOS（Key Logic，1983 起；**1991 年 Key Logic 倒闭，架构随公司一同濒死**，后由 EROS、CapROS 等继承）。一手架构文档：【读原文】*The KeyKOS Architecture*（Norman Hardy，Operating Systems Review，1985 年首发，此为 1990 年第八版）：<https://pdos.csail.mit.edu/6.828/2008/readings/keykos-osr.pdf>
  - EROS（Johns Hopkins，1990s 末–2000s 初；**已终止**，后继为 CapROS/Coyotos，亦未成为可用系统）：Jonathan S. Shapiro, Jonathan Adams, *Design Evolution of the EROS Single-Level Store*, USENIX ATC 2002：<https://www.usenix.org/conference/2002-usenix-annual-technical-conference/design-evolution-eros-single-level-store>
  - Twizzler（UC Santa Cruz，2020 起，**研究原型，仍在推进**）：*Twizzler: A Data-centric OS for Non-volatile Memory*（NSF 公开存取副本：<https://par.nsf.gov/servlets/purl/10315206>；代码 <https://github.com/twizzler-operating-system/twizzler>）。核心机制是**指针即能力**：把 NVM 的持久分配与基于对象的指针绑定成同一件事。
  - Forest（Stony Brook，2010s）：面向持久内存的编程模型；**未找到**我抓取成功的一手论文全文，仅索引见 Stony Brook FSL 的论文列表（<https://www.fsl.cs.stonybrook.edu/>）——此处按约束标注：**该条目的具体论证未找到一手来源**。
- **反面论证**：它没赢是因为**持久性一旦成为默认语义，「删除」与「升级」就成了难题，而整个既有软件世界假设「重启即重置」**：进程崩溃后内存清空是特性不是缺陷。EROS 三代设计本身的演化史就是证据——论文标题里的「Design Evolution」暗示前两代设计在实践中被发现有问题。
- **单人一年可实现性**：**低**（作为 v1 主线），**中**（作为一个可选子系统）。单级存储要求原子提交、崩溃一致性、跨重启的对象图、以及垃圾回收或事务化回收的完整设计，任何一处没做对都会数据损坏；这与 busybox 需要的「可靠 VFS + 可靠块设备」正是同一个坑的两种挖法。可行路径只有一个：**不做单级存储，但把 VFS 底下的块层做成写时复制 + 显式事务边界**，保留将来接单级存储的接缝。

### A.3 能力系统（capability-based）

- **核心命题**：一切权限皆能力——**能力既是命名也是授权**，内核只做「传递、派生、撤销」，不做「检查表查询」。
- **消解了什么复杂度/bug**：**confused deputy** 与 **TOCTOU 授权窗口**。传统 Unix 里 `open()` 返回的 fd 只是一个整数索引，权限检查发生在打开时，而后续每一次 `read` 都依赖「路径当时解析对了」；能力模型里凭证本身不可伪造，授权与引用是同一次事件。第二种被消解的是**撤销与生命周期的正确性**：对象在最后一个能力消失时死亡，不需要引用计数纪律。
- **代表实现**：
  - KeyKOS（1983–1991，**已死**；架构文档见 A.2）
  - EROS（**已终止**）：*EROS: a fast capability system*, SOSP 1999, DOI [10.1145/319151.319163](https://dl.acm.org/doi/10.1145/319151.319163)（【仅索引确认】）
  - seL4（NICTA/Data61，2009 起，**活跃**，商业部署于 DARPA 项目与多个工业场景）：能力内核实现在官方手册中定义：<https://sel4.systems/>
  - Genode（Genode Labs，2006 起，**活跃**，有商业支持）：官方对自身的定位是「递归沙箱」——每个程序在自己的沙箱里，只被授予完成其目的所需的权限与资源，子沙箱可递归创建（【已核实存在】，官方文档：<https://genode.org/documentation/genode-foundations/26.05/introduction/Operating-system_framework.html>）
  - Fuchsia / Zircon handles（Google，2016 起，**活跃**）：官方文档 <https://fuchsia.dev/fuchsia-src/concepts/kernel/handles>
  - CHERI（Cambridge + SRI，2010 起，**活跃**；ARM Morello 是其工业原型）：*CHERI: Hardware-Enabled C/C++ Memory Protection at Scale*, IEEE S&P 2024（【仅索引确认】DOI [10.1109/MSEC.2024.3396701](https://dl.acm.org/doi/abs/10.1109/MSEC.2024.3396701)）；RISC-V CHERI 规范草案（**对你直接相关**）：<https://github.com/riscv/riscv-cheri>；Arm Morello 官方页：<https://developer.arm.com/architectures/morello>
- **反面论证**：它没赢（在通用计算领域）是因为**能力只解决授权，不解决命名与持久化**——没有文件系统之前，能力需要一个「初始能力从哪来」的引导结构；更实际的原因是**POSIX 的 ABI 把 fd 定义成小整数**，能力必须被降级成句柄表才能兼容，而降级之后 confused deputy 又回来了。Unix 的单一用户/单一 root 模型足够便宜，能力模型要求应用与库全链条配合，迁移成本由整条生态承担。
- **单人一年可实现性**：**高**（作为内核内部机制），**低**（作为对应用暴露的 ABI）。建议路线：**内核对象全部用能力式引用计数与显式派生子集实现（消灭 fd 表竞争、消灭句柄泄漏），但对外仍暴露整数 fd**。这是 Fuchsia 与 seL4 生态都在做的降级策略，且它不破坏 busybox。

### A.4 对象与端口：Mach ports / NT 对象管理器 / QNX 消息传递

- **核心命题**：一切皆对象，对象之间只通过端口（port）或消息传递交互；内核只做「命名、引用计数、消息投递」。
- **消解了什么复杂度/bug**：**资源生命周期的分散管理**。Unix 里 fd、进程、共享内存、信号量各有各的命名与销毁规则；NT 的对象管理器把文件、设备、线程、进程、事件、互斥体、信号量、注册表键、Job、Section、访问令牌、符号链接统一成「对象头 + 对象体」，由同一次创建/销毁/访问检查路径管理（【已核实存在】，Microsoft Learn 官方文档：<https://learn.microsoft.com/en-us/windows-hardware/drivers/kernel/windows-kernel-mode-object-manager>）。第二种消解的是**跨进程权限传递的显式化**：端口是可以被传递的句柄，因此「把某个资源的访问权交给另一个进程」是一件有名字的事，而不是「fork 时继承 + 之后用信号通信」。
- **代表实现**：
  - Mach（CMU，1986 起；作为**独立内核已死**，但**它的抽象活着**——macOS/XNU 与 GNU Hurd 是其后裔）：*MACH: A New Kernel Foundation for UNIX Development*（【已核实存在】[PDF 副本](https://pdfs.semanticscholar.org/c2fb/bdd11f1c96d06146a9496bee96697d587d81.pdf)）
  - Windows NT 对象管理器（1993 起，**活跃**）：官方文档同上；对象类型的官方列举见 <https://learn.microsoft.com/en-us/windows/win32/sysinfo/object-manager>
  - QNX Neutrino（1980s 起，**活跃**，车载量产）：官方文档对其模型的表述是「微内核 + 消息传递」：<https://www.qnx.com/developers/docs/7.1/com.qnx.doc.neutrino.sys_arch/topic/about.html>
- **反面论证**：Mach 没赢是因为**它把「一切」都变成了端口，于是每一次 I/O 都变成多次 IPC 与数据拷贝**，这在 1980s 硬件上是数量级的代价（见 X.4）；NT 没赢（即没有成为通用范式）是因为**它的对象管理器是单一内核内的实现选择，不是可移植的抽象**——它不解决跨机、跨语言的组合问题，别人学到的是「你也可以在宏内核里做对象表」，而不是「你应该这样组织 OS」。QNX 赢了它的细分市场（实时），但代价是**消息传递的同步语义让应用必须重写**，因此它从未成为通用计算的竞争者。
- **单人一年可实现性**：**高**（作为内核内部结构），**中**（作为对外 ABI）。内核里做对象头 + 类型化句柄表 + 引用计数是纯收益（这一招同时覆盖 A.3 的建议）。对外暴露端口模型则意味着 POSIX 层要变成「在端口之上的模拟层」，这对单人项目是灾难性的范围扩张。

### A.5 Actor / 消息传递 / 软件隔离进程：Singularity、Barrelfish

- **核心命题**：一切皆消息；隔离由语言/类型系统保证，内核只做「调度与消息路由」，不做地址空间切换。
- **消解了什么复杂度/bug**：**地址空间隔离的性能税与跨域通信的样板代码**。Singularity 的 SIP（Software-Isolated Process）把「进程间通信」变成类型检查过的通道调用，通信不需要内核参与数据拷贝，也不需要上下文切换（同地址空间内）；同时因为语言保证内存安全，**「用户程序搞坏内核」这一类 bug 由编译器而非 MMU 排除**。Theseus（Rice，OSDI 2020）把这条思路推到「intralingual state management」：内核内部的状态所有权也由语言管理，因此「谁在什么时候释放了这块内存」在内核内部也成为类型问题（【已核实存在】[ACM 收录页](https://dl.acm.org/doi/10.5555/3488766.3488767)）。
- **代表实现**：
  - Singularity（Microsoft Research，2003–2008 前后；**研究项目已结束**）：项目与论文索引见官方存档页（Microsoft Learn 归档博客，**属官方一手但非论文**）：<https://learn.microsoft.com/en-us/archive/blogs/alfredth/singularity-a-research-operating-system>；核心论文 *Singularity: Rethinking the Software Stack* (2007) 与 SIP 论文（ASPLOS 2006）【仅索引确认】，另有 MIT 6.828 课程收录的讲义 PDF（**属教学转载，不是一手**）：<https://pdos.csail.mit.edu/6.828/2017/lec/l-singularity.pdf>
  - Theseus（Rice，2019–2022；**研究原型，已基本停止**）：论文页 <https://www.usenix.org/conference/osdi20/presentation/boos>
  - RedLeaf（OSDI 2020，**研究原型**）：与 Theseus 同期，探索「语言级隔离 + 不依赖 MMU 的内核」，【仅索引确认】
- **反面论证**：它没赢是因为**它要求全世界重写**——语言安全边界只在**所有代码都用同一种安全语言编写**时成立，而现实是 C/C++ 的存量与 ABI 是既成事实；一旦要运行不可信的原生代码，就必须把 MMU 隔离加回来，于是单地址空间的全部性能收益消失。
- **单人一年可实现性**：**中**。作为**内核内部纪律**（用 Rust 的 `unsafe` 收敛点，或用 C++ 的 RAII + 静态分析约束）是可行的，也是 Asterinas（B.5）已经证明的路线。作为**对外的进程模型**（要求用户程序也由你编译）意味着你放弃 busybox——这在 v1 是自杀。

### A.6 一切皆语言/对象/映像：Lisp Machine、Smalltalk、Oberon

- **核心命题**：系统就是语言运行时；一切皆 s-expression / 对象 / 模块；**没有「程序」与「系统」的边界，只有活的、可被自身修改的映像**。
- **消解了什么复杂度/bug**：**「保存-编译-链接-部署-重启」这条断层**。在 Lisp 机与 Smalltalk 里，修改一个函数就是替换一个对象，系统可以**在运行中自我修改并保留全部状态**；「配置」不是文件而是映像的一部分，因此**不存在「配置文件与运行时不一致」这类问题**。这是历史上真实存在过的另一种计算体验，而不是幻想：Smalltalk-80 的「直接操作」把对象宇宙本身当成用户界面。
- **代表实现**：
  - MIT Lisp Machine / CADR（1970s 末–1980s；**硬件已死**）。一手文档：*Lisp Machine Manual*（MIT AI Lab，1981 及后续版本）——**该手册的一手抓取源未找到可稳定访问的官方 URL**，仅确认其被 ACM SIGART Bulletin 收录（DOI [10.1145/1056737.1056738](https://dl.acm.org/doi/10.1145/1056737.1056738)，【仅索引确认】）；MIT CADR 文档的档案扫描件（bitsavers/Internet Archive，**属第三方档案，不是作者发布**）：<https://archive.org/details/bitsavers_mitcadrLM2_33320110>
  - Symbolics Genera（商业，1980s–1990s；**公司 1993 年破产**，后由社区以 Open Genera 延续，边缘存活）
  - Xerox Alto / Smalltalk-80（1973 起；**Alto 是历史机器，Smalltalk 的活体延续是 Squeak/Pharo**）。Alan Kay 博士论文 *The Reactive Engine*（University of Utah, 1969）——一手全文的稳定官方 URL **未找到**（Utah 的档案系统不提供稳定链接），可见的仅是第三方转录（<http://www.dataweb.clrc.ac.uk/inf/pdfs/kay.htm>，**属二手转录**）；Smalltalk-80 的规范文本 *Smalltalk-80: The Language and its Implementation*（Goldberg & Robson, 1983）存在 Xerox PARC 的 PDF 扫描（例如 <http://www.wirfs-brock.com/allen/files/smalltalk/st87/3-Smalltalk-1987-primitives.pdf> 仅为 primitives 章节，**非完整规范**）
  - Oberon（Wirth，ETH Zürich，1987 起；**系统本身已成为历史，但 Project Oberon 仍在维护并可自行构建**）：N. Wirth, J. Gutknecht, *The Oberon System*, Software: Practice and Experience 19(9), 1989, DOI [10.1002/spe.4380190905](https://onlinelibrary.wiley.com/doi/10.1002/spe.4380190905)（【仅索引确认】）；Wirth 的 *Project Oberon* 官方页：<https://people.inf.ethz.ch/wirth/ProjectOberon/>
- **反面论证**：它们没赢是因为**映像模型与「多个不互信的程序共享一台机器」根本冲突**——一个可以自我修改的活体系统无法同时是「一个能被他人审计和隔离的多用户系统」，而这正是 1980s 之后计算的主要场景。价格与生态是第二刀：Symbolics 机器是工作站的数倍价格，而工作站能跑 Unix 与 C。
- **单人一年可实现性**：**低**（作为完整系统），**中**（作为「活的可修改系统」这一条属性的最小实现）。Oberon 是这一族里唯一对单人友好的：它的内核极小（Wirth 的完整系统在今天的教科书里可以被一个学期读完），它的「语言与系统同构」意味着没有 FFI 边界——**代价是它不可能跑 busybox**，因为它没有 POSIX ABI 这回事。

### A.7 unikernel / library OS

- **核心命题**：内核只做「把硬件交给一个单一应用」，一切 OS 服务作为库链接进应用，**没有用户态/内核态之分**。
- **消解了什么复杂度/bug**：
  1. **特权边界本身带来的开销与攻击面**：没有系统调用、没有上下文切换、没有通用驱动与通用协议栈，镜像即应用。
  2. **「通用 OS 的抽象替应用做了错误假设」**：MirageOS 的论证是云上每个应用只需极少子系统，通用 OS 的抽象是纯粹的负担。
- **代表实现**：
  - MirageOS（Cambridge，2013 起，**活跃**）：官方论文索引 <https://mirage.io/papers>；*Unikernels: Library Operating Systems for the Cloud*（ASPLOS 2015）【仅索引确认】
  - IncludeOS（芬兰，2014 起；**已基本停止活跃开发**，官方仓库长期低活动——此判断基于 GitHub 活动观察，属**二手观察**，未找到官方终止声明）
  - Unikraft（NEC/Imperial 等，2017 起，**活跃**，Linux Foundation 项目）：*Unikraft: Fast, Specialized Unikernels the Easy Way*, EuroSys 2021（【仅索引确认】，官方页 <https://unikraft.org/>）
  - WASI/Wasmtime 作为 libOS（Bytecode Alliance，2019 起，**非常活跃**）：WASI 0.2 于 2024 年 1 月正式发布并已稳定（现已被 [WASI 0.3](https://wasi.dev/releases/wasi-p3) 取代但广泛支持），官方发布说明：<https://wasi.dev/releases/wasi-p2>
- **反面论证**：它没赢是因为**「一个应用一个内核」与「一台机器多个应用」的比例不对**——云上的主流形态是容器（多应用共享内核），unikernel 要处理的是「每一份都独立打包与升级」的运维成本；此外，去掉特权边界也就去掉了「同一个抽象上跑别人写好的程序」的能力，生态无法复用。
- **单人一年可实现性**：**高**。这是全清单里对单人最友好的结构之一：单地址空间、无 fork、无进程调度（可选）、无 POSIX 全兼容压力。**但它的验收标准必须自造**（busybox 不可用），这正是你问的第 Y 节核心矛盾。

### A.8 一切皆日志 / 版本化 / 数据库

- **核心命题**：一切皆追加写日志（或一切皆事务）；内核只做「追加、排序、恢复」，**不做原地更新**。
- **消解了什么复杂度/bug**：
  1. **崩溃恢复的正确性**。LFS 的核心论证是小文件写与随机写让「原地更新」在最坏情况下需要多次寻道，而把所有写变成顺序追加后，恢复变成「重放尾部」。Rosenblum & Ousterhout, *The Design and Implementation of a Log-Structured File System*, ACM TOCS 10(1), 1992, DOI [10.1145/146941.146943](https://dl.acm.org/doi/10.1145/146941.146943)（【仅索引确认】；Berkeley 技术报告页 <https://www2.eecs.berkeley.edu/Pubs/TechRpts/1992/6267.html>）
  2. **写放大与元数据更新的锁竞争**。BetrFS 的论证是「写优化数据结构」（Bε-树）在**内核文件系统内部**可用，且对随机写与小文件有数量级收益：*BetrFS: A Right-Optimized Write-Optimized File System*（FAST 2015）与 *BetrFS: Write-Optimization in a Kernel File System*（ACM TOS 11(4), 2015, DOI [10.1145/2798729](https://dl.acm.org/doi/abs/10.1145/2798729)）（【仅索引确认】）；项目当前状态见 Stony Brook FSL（<https://www.fsl.cs.stonybrook.edu/>；**活跃度未从官方页确认**；vmware-labs/verified-betrfs 为后续衍生物，属**二手观察**）
  3. **构建与运行状态不一致**。Nix 的论证更彻底：如果构建是**纯函数**（输入决定输出、无副作用、无隐藏依赖），那么「系统状态」就是可推导的，「在我的机器上能跑」这类问题被结构性地消灭。E. Dolstra, *The Purely Functional Software Deployment Model*, 博士论文, Utrecht University, 2006（【仅索引确认】<https://researchr.org/publication/Dolstra2006>；Nix LISA 2004 论文 *Nix: A Safe and Policy-Free System for Software Deployment*）；官方手册：<https://nixos.org/manual/nixos/stable/>
- **「OS as a database」这一条**：我**未找到**可靠的一手论文。检索到的候选（KernFS、Buzz 等）在我的核查中无法确认标题/作者/会议，因此按你的约束，此处明确标注：**未找到一手来源，本文不给出该子条目的结论**。唯一在「事务性底座」方向上有明确一手材料的是 FoundationDB Record Layer（SIGMOD 2019，工业论文，见 [SIGMOD 2019 工业论文列表](https://sigmod2019.org/sigmod_industry_list)），但它是**数据库层面的工作，不是 OS 抽象层面的工作**——把它当作「OS 可以建立在事务 KV 之上」的可行性证据可以，当作 OS 设计思想则证据不足。
- **反面论证**：日志结构化在**闪存与 SSD 普及后失去了它的核心动机**（寻道成本不再是瓶颈），而 FTL 与混合层的出现让「OS 层再写一遍日志」变成冗余；版本化文件系统的失败原因是**空间与用户心智成本**：用户不理解为什么删除文件不释放空间（Nix 的 store 也有同样的接受成本）。
- **单人一年可实现性**：**高**（作为文件系统的一个实现策略），**中**（作为系统级哲学）。具体建议见第 Y 节第 1 档：**v1 直接做写时复制 + 日志式元数据的只读 initramfs，就已经吃到了这一族 80% 的收益，而不需要接受它的任何哲学负担。**

### A.9 Urbit：一切皆确定性事件日志 + 命名空间

- **核心命题**：整台机器是一个确定性函数——**事件日志是唯一真实状态**，命名空间（Azimuth 身份与 `%` 层级）是它的持久化结构；内核只做「按序求值事件」。
- **消解了什么复杂度/bug**：**状态漂移与不可复现**。如果所有输入都是事件、所有求值都确定，那么状态可以从日志重放，因此「升级」「回滚」「多机同步」都变成同一个操作的实例。这一条在概念上是自洽且干净的（一个函数式解释器 + 事件日志）。
- **代表实现**：Urbit（Yarvin，2002 起；**活跃但生态极小**；公司 Tlon 在 2010s–2020s 多次重组，社区以 grants 维持）。一手材料：官方运行时文档 <https://docs.urbit.org/>；白皮书 *Urbit: A Solid-State Interpreter*（FOSDEM 2018 归档副本：<https://archive.fosdem.org/2018/schedule/event/urbit/attachments/paper/1887/export/events/attachments/urbit/paper/1887/whitepaper.pdf>）
- **反面论证**：它没赢的原因是**确定性要求把一切不确定性关在门外**，而真实世界的输入（网络、时间、随机、硬件）全都是不确定的，因此必须引入「效果」（effects）与「注入」（injection）机制，而这套机制把复杂度又搬了回来；加上自造语言与自造身份体系，入门成本高到几乎无法形成开发者规模。
- **单人一年可实现性**：**低**（作为完整系统）。但其中一条子属性——**确定性重放日志 + 快照**——是单人可实现的，而且它和你 v1 的 e2e 验收直接相关：**如果你的内核能录下事件日志并确定性重放，你的 L2/L3 测试就获得了「卡死时可以重放现场」的能力**。这是我从这份清单里最想推荐给你的「偷来的一条」。

---

## 2. B 族：结构哲学（内核该有多大、该有几个）

### B.1 外核 exokernel（MIT PDOS，1995）

- **核心命题**：内核只做**复用与保护**（secure binding / visible revocation / abort），**不做任何抽象**；抽象交给链接进应用的 libOS。
- **消解了什么复杂度/bug**：**「内核替应用做的每一次猜测」**。原文（【读原文】）："mechanism is policy, albeit with one less layer of indirection"——机制也是策略，只是少一层间接；因此 **exokernel 不是「优化抽象」，而是「消灭抽象」**。配套论证：应用比内核更清楚自己的资源管理目标（"Applications know better than operating systems what the goal of their resource management decisions should be"）。
- **代表实现**：MIT ExOS/Aegis 原型（1995–1997，**已死**）；思想后裔是 **unikernel 系（A.7）与 Xen 的「OS 降级为 domain」（B.5）**——也就是说，**它作为内核架构失败了，但作为论证活了下来**。
- **一手来源**：【读原文】D. R. Engler, M. F. Kaashoek, J. O'Toole Jr., *Exokernel: An Operating System Architecture for Application-Level Resource Management*, SOSP 1995 /（此处为 ASPLOS 系列同名论文 PDF，内容一致）：<https://pdos.csail.mit.edu/6.828/2008/readings/engler95exokernel.pdf>
- **反面论证**：它没赢是因为**消灭抽象等于消灭可移植性**：libOS 直接绑定硬件细节，换一个网卡就要重写 libOS 的对应部分；同时「每个应用自带 libOS」在 1990s 的内存与缓存容量下不现实，而**内核不做抽象也就无法为「别人的程序」提供运行环境**——这条路必然走向 unikernel 的封闭生态。
- **单人一年可实现性**：**中**。作为**内部架构纪律**（内核不预设调度策略、不预设页替换策略，全部通过接口暴露给上层策略模块）完全可行且是好设计。作为**对外哲学**（要求应用自带 libOS）则与你 v1 的目标直接冲突。

### B.2 多内核 multikernel（Barrelfish，SOSP 2009）

- **核心命题**：内核不是「一个跑在多核上的内核」，而是**每个核一个内核实例 + 核间显式消息传递**；一切共享状态改为复制 + 一致性协议。
- **消解了什么复杂度/bug**：**共享内存多核的一致性成本与锁竞争**。Barrelfish 的论证是：现代多核之间共享缓存的一致性代价与不可预测性使「一个内核管所有核」的模型不再划算，显式消息化让跨核通信成本可见、可调。相关一手材料：*The Multikernel: A New OS Architecture for Scalable Multicore Systems*, SOSP 2009（ETH Zurich 的 Barrelfish 论文索引页与项目文档：<https://barrelfish.org/publications/>）
- **代表实现**：Barrelfish（ETH Zurich + Microsoft Research，2007–2015 前后；**项目已基本停止**，2015 年有官方《The State of the Barrelfish Project》讲演记录 <https://people.inf.ethz.ch/~dcock/slides/state_of_bf_2015.pdf>）
- **反面论证**：它没赢是因为**它把「共享内存」这个最便宜的 IPC 变成了一次协议往返**，从而牺牲了单机多核上最常用的通信模式；同时它需要硬件与编程模型同步改变，而 Linux 用 NUMA 感知调度 + RCU 等「局部优化」拿到了足够的收益。
- **单人一年可实现性**：**低**。你 v1 明确不做 SMP（见 [OS制作标准.md](../OS制作标准.md) S1.3），多内核在这个前提下无从谈起。它的**唯一可借用物是哲学**：把「跨核共享」当成显式代价而非免费福利——这在未来做 SMP 时是有价值的直觉。

### B.3 框内核 framekernel（Asterinas）

- **核心命题**：内核只有一小块「框架」允许 `unsafe`，其余全部是安全代码；**内核只做不可绕过的机制，语言安全边界承担其余举证责任**。
- **消解了什么复杂度/bug**：Rust 内核的两个现实问题——(1) `unsafe` 遍布导致 TCB 事实上不可信；(2) 「全部重写成安全语言」的收益无法度量。framekernel 的做法是**把 TCB 显式化并最小化**：Asterinas 的 TCB 约为代码库的 **14.0%**，并且它**完整提供 Linux ABI**（论文摘要自述支持 210+ 个 Linux 系统调用，性能与 Linux 相当）。
- **代表实现**：Asterinas（Ant Group + 南方科技大学 + 北大，2022 起，**活跃**）。一手来源（【已核实存在】，我实际抓取了会议页与项目文档）：
  - 论文：Yuke Peng et al., *ASTERINAS: A Linux ABI-Compatible, Rust-Based Framekernel OS with a Small and Sound TCB*, USENIX ATC 2025, pp.307–323：<https://www.usenix.org/conference/atc25/presentation/peng-yuke>
  - 项目文档（含 framekernel 架构章）：<https://asterinas.github.io/book/kernel/the-framekernel-architecture.html>
  - 部署平台表（**RISC-V 64 目前是 Tier 2：有 CI 构建检查与基础测试，未覆盖全测试套件**）：<https://asterinas.github.io/book/kernel/index.html>
- **反面论证**：它太新（2025 年论文），**「能不能跑忙碌的日常负载」尚未被时间证明**；而且它用 Rust 换取了单人的可维护性，代价是**你必须放弃 C++**（见下条可行性）。
- **单人一年可实现性**：**中**。作为**架构思想**，它对你**高度适用且成本极低**：你不需要 Rust 也能做到「把 unsafe/裸指针/内联汇编收敛到一个允许的模块集，并用 CI 机械检查」（你的 S4.2 二进制体检已经在这个方向上）。作为**直接照搬的实现**，对你不可行——你锁定 C++（S1.2），而 framekernel 的收益主要来自 Rust 的所有权检查。

### B.4 分离内核 separation kernel（MILS、seL4）

- **核心命题**：内核**只做分区与信息流隔离**，不提供任何数据共享抽象；每个分区只能通过预定义的、可审计的通道通信。
- **消解了什么复杂度/bug**：**隐蔽信道与「隔离策略无法被证明」的问题**。分离内核的目标不是「性能」也不是「功能」，而是让「分区 A 无法影响分区 B」成为**可被形式化论证的命题**，而不是「我们小心地写对了」。seL4 的贡献是把这条命题做成了机器检查的证明。
- **代表实现**：MILS（NSA 等多方的多级安全架构规范）、seL4（**活跃**）。一手来源：
  - seL4 项目与验证成果总览：【已核实存在】<https://sel4.systems/>；验证项目页（旧版）：<https://trustworthy.systems/projects/OLD/seL4-verification/>（该 URL 含 `/OLD/`，说明官方已重排站点结构，引用时请注意时效）
  - 形式化验证论文：G. Klein et al., *seL4: Formal Verification of an OS Kernel*, SOSP 2009（【仅索引确认】）
- **反面论证**：它没赢（在通用计算上）是因为**证明的成本高于被保护资产的价值**，且验证是**针对特定配置的一次性证明**——你重新配置内核（换个驱动、开个特性）就不再享有该证明，而通用 OS 每天都在变。
- **单人一年可实现性**：**低**（形式化验证部分），**高**（分区思想本身）。**不要试图做形式化验证**（你的 S1.3 已把它列为 Non-goal，这是正确的）。可以借用的是「把隔离策略写成一个可检查的表，而不是散布在代码里的 if」——这在宏内核里表现为能力表/页表权限位审计。

### B.5 自虚拟化 / 递归虚拟化：IBM VM/370、Xen

- **核心命题**：内核只做「把硬件切成多个完整机器」；**OS 降级为被调度的 domain**，或者干脆让 OS 自己也是虚拟机的客人。
- **消解了什么复杂度/bug**：**「让旧软件原封不动跑起来」这件事本身**。VM/370 的洞察是：如果 VMM 忠实地暴露硬件接口，那么任何 OS 都不需要被理解、被移植、被信任——它只是一个进程。这消灭的是**兼容性与迁移的复杂度**（不是内核 bug 类）。Xen 的论证则把它变成性能论证：*Xen and the Art of Virtualization*, SOSP 2003（【仅索引确认】）主张对 x86 做「准虚拟化」以接近原生性能。
- **代表实现**：IBM VM/370（1972 起，**其系统族（z/VM）至今在大型机上活跃**，是全清单里活得最久的之一）。一手文档：IBM *VM/370 Operating Systems in a Virtual Machine* (GC20-1821-0, Feb 1976)——Bitsavers 的 IBM 手册扫描：<http://www.bitsavers.org/pdf/ibm/370/VM/370/Release_3/GC20-1821-0_VM370_Operating_Systems_in_a_Virtual_Machine_Rel_3_Feb76.pdf>（**第三方档案扫描，非 IBM 官方站**）。Xen（Cambridge，2003 起；Xen Project 现为 Linux Foundation 项目，**活跃**）：<https://xenproject.org/>
- **反面论证**：自虚拟化没赢（在微机上）是因为 **x86 的早期虚拟化漏洞要求改 OS（半虚拟化），而 VMware 用二进制翻译绕过了这一要求**——市场奖励的是「客人不用改」，而不是「VMM 更优雅」。VM/370 之所以长期成立，是因为整个大型机生态由 IBM 单方面统一，这个条件在 PC 上不复存在。
- **单人一年可实现性**：**低**（做完整 VMM），**高**（借用其架构直觉）。**对你有实际价值的版本**是：**把自己内核的页表与 trap 出口设计成「即使是 Linux 也能被当成一个普通进程跑」的形状**——也就是把「内核接口 = 硬件接口的超集」当作一种可测试性优势。这与你 v1 的纯 S 模式 + OpenSBI 环境天然契合（你本来就生活在一个 VMM 之下）。

---

## 3. C 族：交互与用户模型

### C.1 Oberon（Wirth）：极小内核 + 语言与系统同构 + 活的可修改系统

- **核心命题**：系统 = 语言 + 一个极小的内核；**一切皆模块/对象**，系统在运行中可被修改与重载。
- **消解了什么复杂度/bug**：**「抽象层数」本身**。Oberon 的论证不是征服功能，而是**证明功能可以被砍到什么程度而系统仍然可用**：完整 GUI 系统、编译器、编辑器，全部在一个可以在一个学期内读懂的规模里；与此同时，「模块可以在运行时被替换」消灭了「改一行代码要重启整个系统」的循环。Wirth 自己的表述集中在 *Project Oberon* 书中（官方页：<https://people.inf.ethz.ch/wirth/ProjectOberon/>）。
- **代表实现**：Oberon 系统（ETH Zurich，1987–1990s，**系统已历史化，Project Oberon 作为教学系统仍在维护**）；后裔 A2 / Bluebottle（ETH，2000s，**已停止**）。
- **一手来源**：N. Wirth, J. Gutknecht, *The Oberon System*, Software: Practice and Experience 19(9), 1989, DOI [10.1002/spe.4380190905](https://onlinelibrary.wiley.com/doi/10.1002/spe.4380190905)（【仅索引确认】）；Wirth 的 *Project Oberon*（书 + 完整源码，2005/2013 版）：<https://people.inf.ethz.ch/wirth/ProjectOberon/>
- **反面论证**：它没赢是因为**极小是有条件的——它把「支持别人写的软件」这件事排除在外了**。一个没有 POSIX ABI、没有 C 生态、没有驱动的系统在教育场景是优点，在通用计算场景是致命伤。
- **单人一年可实现性**：**高**（如果目标就是学结构），**0（如果目标是跑 busybox）**。**这是本文最想提醒你的一条**：Oberon 是「单人一年能做出一个完整系统」的历史证明，但它的成就恰恰建立在**放弃兼容性**之上。你现在的目标是「跑 busybox」，这两个目标在方法论上是对立的，**不要同时追**。

### C.2 Lisp Machine：一切皆 s-expression，活的映像

- **核心命题**：机器就是 Lisp 运行时；**代码与数据同构**，因此「调试器」「编辑器」「编译器」都是同一个对象空间里的函数。
- **消解了什么复杂度/bug**：**「开发环境与运行环境分离」**。在 Lisp 机上，修复 bug 是在活体里替换一个函数定义，并保留全部上下文——这消灭了「复现」「重启」「重新进入状态」这一整类开销。这一条有真实的生产力证据：1980s 的 Lisp 机在专家手里开发速度远超同期工作站，直到硬件性价比翻转。
- **代表实现**：MIT CADR（1970s 末）、Symbolics（1980s）、TI Explorer；**全部已死**，唯一的活体延续是 Emacs + SBCL/CL 与 Open Genera（边缘）。
- **一手来源**：【仅索引确认】*Lisp Machine Manual*（MIT AI Lab；ACM SIGART Bulletin 收录 DOI [10.1145/1056737.1056738](https://dl.acm.org/doi/10.1145/1056737.1056738)）；**未找到由 MIT 官方提供的稳定全文 URL**，可见的完整扫描件来自第三方档案（Internet Archive 的 MIT CADR 文档集：<https://archive.org/details/bitsavers_mitcadrLM2_33320110>）。
- **反面论证**：它没赢是因为**性能/价格比**：专用 Lisp 硬件打不过批量生产的工作站，而软件一旦要跑在别人更便宜的硬件上，「系统 = 语言运行时」就退化成了「系统上装一个语言运行时」。**这是全清单里最干净的「技术优雅败给经济性」案例。**
- **单人一年可实现性**：**低**（作为操作系统），**高**（作为「活的可修改系统」的一条子属性：热重载驱动与文件系统模块）。

### C.3 Smalltalk / Xerox Alto：直接操作与对象宇宙

- **核心命题**：一切皆对象，一切交互皆直接操作；**用户界面与对象模型是同一件事**。
- **消解了什么复杂度/bug**：**「界面是对系统的一次翻译」**。在 Smalltalk 里，界面所操作的就是系统本身的对象，因此不存在「GUI 显示的状态与真实状态不一致」这一层（今天所有 GUI 都要处理的 MVC 同步问题）。这是**问题消解**的一个漂亮案例，只是被消解的是「应用开发」而不是「内核」。
- **代表实现**：Xerox Alto（1973，**已死**）、Smalltalk-80（**活体延续是 Squeak/Pharo，活跃**）。
- **一手来源**：【仅索引确认】A. Goldberg, D. Robson, *Smalltalk-80: The Language and its Implementation*, Addison-Wesley, 1983（通称「蓝皮书」）；**未找到 Xerox 官方托管的完整 PDF**，检索到的稳定副本为第三方扫描（<http://www.wirfs-brock.com/allen/files/smalltalk/st87/3-Smalltalk-1987-primitives.pdf>，仅 primitives 章节）。Alan Kay 博士论文 *The Reactive Engine*（Utah, 1969）：**未找到官方稳定 URL**，可见者均为第三方转录。
- **反面论证**：它没赢是因为**它假设「使用者理解对象模型」**，而多数使用者不关心；同时 Smalltalk 的映像模型与宿主 OS 的进程/文件模型不兼容，导致它最终以「一个应用」的形态活着（Squeak/Pharo），而不是以「一台机器的 OS」的形态活着——**这条退化路径与你上文 A.6 的失败原因完全相同。**
- **单人一年可实现性**：**低**（作为 OS）。可借鉴的只有一条：**如果你的内核有一个「对象浏览器/状态查看器」而不是一堆 printk，你的调试效率会有量级变化**——这是单人项目里最划算的一次投入。

### C.4 Web as OS / 一切皆 URL、Cloudflare Workers、wasm-based OS

- **核心命题**：一切皆可寻址资源（URL）；执行单元是**被隔离的、可随时启动与丢弃的沙箱**，而不是持久进程。
- **消解了什么复杂度/bug**：
  1. **冷启动与状态管理的复杂度**。Workers 的模型是「请求进、结果出」，没有常驻进程、没有本地可变状态，因此「实例泄漏」「状态不一致」这类问题在模型层面不存在。Cloudflare 官方文档对其隔离机制的描述：<https://developers.cloudflare.com/cloudflare-for-platforms/workers-for-platforms/reference/worker-isolation/>
  2. **可组合性**。WebAssembly Component Model 以 WIT 描述接口、以 component 为组合单元，官方规范文档：<https://component-model.bytecodealliance.org/>；WASI 定义了从 CLI 到 HTTP 的标准「世界」（worlds），见 <https://wasi.dev/releases/wasi-p2>。
- **代表实现**：Cloudflare Workers（2017 起，**非常活跃**）、Deno Deploy、Fastly Compute；WASI/Wasmtime（**非常活跃**，WASI 0.2 于 2024 年 1 月正式发布，现由 0.3 取代）。
- **反面论证**：它没赢（作为 OS）是因为**它没有 OS 要解决的那些问题**：没有多租户的本地设备、没有持久可变状态、没有离线、没有你需要的那种「一台机器上的多个协作进程」。它把「无状态 + 快速销毁」当优点，而这恰恰是通用 OS 需要提供的能力的反面。
- **单人一年可实现性**：**中**。可行的形态是**在你内核里跑一个 wasm 解释器/JIT 作为独立的「应用模型」**，与 POSIX 进程模型并存；但**不要**把它当主线——wasm 运行时本身就是一个大项目。

---

## 4. D 族：安全与正确性

### D.1 形式化验证（seL4）

- **核心命题**：内核只做**可被机器证明的属性集**；正确性不是测试结论，而是定理。
- **消解了什么复杂度/bug**：**「测试覆盖不到的角落」**。seL4 的完整功能正确性证明（SOSP 2009）消灭的是「实现与规范之间的偏差」这一类 bug，且证明是不可反驳的。它同时建立了「证明与代码必须同步演进」的工程方法（证明与实现共同维护）。
- **代表实现**：seL4（**活跃**，有商业部署）。一手来源：【已核实存在】<https://sel4.systems/>、<https://trustworthy.systems/projects/OLD/seL4-verification/>；论文 G. Klein et al., *seL4: Formal Verification of an OS Kernel*, SOSP 2009（【仅索引确认】）。
- **反面论证**：它没赢（在通用计算上）是因为**成本与「配置依赖」**：证明针对特定配置，改动即失效；且证明只能保证「规范被实现」，不能保证「规范是你要的」——**验证的边界永远是规范，不是需求**。
- **单人一年可实现性**：**低**。你的协议已经把形式化验证列为 Non-goal，这是正确的决策。**唯一值得偷的是它的工程纪律**：先写不变式，再写实现，并让 CI 检查不变式（你的 P2.4 接口不变式表已经在这个方向）。

### D.2 语言即安全边界（Singularity、Theseus、RedLeaf）

- **核心命题**：内核只做「调度与通信」；**内存安全由类型系统保证**，因此可以去掉地址空间切换，甚至去掉页表级隔离。
- **消解了什么复杂度/bug**：**「越界写导致的内核崩溃」这一类 bug**，以及**跨域通信的拷贝开销**。Theseus 的进一步论证是把「状态所有权」也纳入类型系统，于是**内核内部的资源泄漏也成为类型问题**（*Theseus: an experiment in operating system structure and state management*, OSDI 2020）。
- **代表实现**：Singularity（MSR，**研究项目已结束**）、Theseus / RedLeaf（**研究原型**）、Asterinas 的 OSTD 框架（**活跃**，见 B.3）。
- **一手来源**：Theseus OSDI 2020 论文页 <https://www.usenix.org/conference/osdi20/presentation/boos>；ACM 收录 <https://dl.acm.org/doi/10.5555/3488766.3488767>（【已核实存在】，页面确认标题与会议）。Singularity 的官方一手材料为 MSR 项目页与论文（**未找到 MSR 官方论文全文的稳定直链**；可用的课程 PDF 属教学转载）。
- **反面论证**：它没赢是因为**它需要编译整个软件世界**（见 A.5），并且一旦承认「不可信原生代码也要能跑」，就必须把 MMU 隔离加回来。
- **单人一年可实现性**：**中**。**用 C++ 的可行替代是「把裸指针与 unsafe 操作收敛到一个模块，并让 CI 机械验证」**，而不是追求语言级证明。收益是真实的：你 P3.5「用户输入不可信」这条纪律手工执行会出错，机械执行不会。

### D.3 CHERI 硬件能力

- **核心命题**：能力下沉到 ISA——**指针即能力**，越界与伪造在硬件层不可能。
- **消解了什么复杂度/bug**：**整个 C/C++ 内存安全的 bug 类**（缓冲区溢出、UAF、类型混淆），且不需要重写代码为安全语言；同时**消除了「能力模型需要 OS 全链条配合」的迁移成本**，因为能力由硬件提供、对源码透明。
- **代表实现**：CHERI（Cambridge + SRI，2010 起，**活跃**）；ARM Morello（2019–2024 原型硬件，**项目已交付，Arm 未宣布将其产品化为通用特性**）；RISC-V CHERI 规范草案（**活跃，与你的平台直接相关**）。一手来源：RISC-V CHERI 规范 <https://github.com/riscv/riscv-cheri>；Arm Morello 官方页 <https://developer.arm.com/architectures/morello>；*CHERI: Hardware-Enabled C/C++ Memory Protection at Scale*, IEEE S&P 2024（【仅索引确认】DOI [10.1109/MSEC.2024.3396701](https://dl.acm.org/doi/abs/10.1109/MSEC.2024.3396701)）；CHERI 项目官方页（Cambridge Computer Laboratory）：<https://www.cl.cam.ac.uk/research/security/ctsrd/cheri/>
- **反面论证**：它没赢是因为**它要求换硬件**——这是所有硬件答案的共同命运；而软件界的惯性（x86/ARM 主流 ISA）不会为一个安全收益承担全行业换芯片的成本。
- **单人一年可实现性**：**低**（你的 QEMU `-machine virt` 不带 CHERI，且你已锁定不做真机）。**唯一对你有意义的是「思想准备」**：如果未来 RISC-V CHERI 进入 QEMU 主线，你的内核若能以「能力表 + 显式派生子集」组织对象，迁移成本会低得多。

---

## 5. Markdown 对比总表

字段：**核心命题 / 消解的问题 / 代表实现（活跃度）/ 单人一年 / 与 busybox 的关系（第 Y 节分档）**

| # | 思想 | 核心命题 | 消解的问题（无则明说） | 代表实现（2026 活跃度） | 单人一年 | busybox 关系 |
|---|---|---|---|---|---|---|
| A.1 | Plan 9 / Inferno | 一切资源皆文件 + 每进程私有命名空间 | 全局命名空间耦合；设备/网络各自为政；跨机边界特殊化 | Plan 9（活着，9P 广泛沿用）/ Inferno（边缘） | 中 | **档 1 可并存**（新增 namespace，不破坏 fd） |
| A.2 | 单级存储 / 正交持久性 | 一切皆持久地址空间，无文件/内存之分 | 存储边界编程模型突变；文件系统一致性整类 | KeyKOS（1991 死）/ EROS（死）/ Twizzler（原型，活） | 低 | **档 3 冲突**（与 VFS 语义正面冲突） |
| A.3 | 能力系统 | 一切权限皆能力（命名即授权） | confused deputy；TOCTOU 授权窗口 | seL4（活）/ Genode（活）/ Fuchsia（活）/ CHERI（活） | 高（内核内）/ 低（对外） | **档 1（内部）+ 档 2（若改 fd 语义）** |
| A.4 | 对象与端口 | 一切皆对象，对象间只走端口/消息 | 资源生命周期分散；跨进程权限传递非显式 | Mach（独立内核死，抽象活）/ NT 对象管理器（活）/ QNX（活） | 高（内部）/ 中（对外） | **档 1（内部对象表）/ 档 2（端口化 POSIX）** |
| A.5 | Actor / 软件隔离进程 | 一切皆消息；隔离由类型系统保证 | 地址空间切换的性能税；跨域通信样板代码 | Singularity（研究结束）/ Theseus、RedLeaf（原型停） | 中 | **档 1（内核内部纪律）/ 档 3（要求用户代码同语言）** |
| A.6 | Lisp 机 / Smalltalk / Oberon | 一切皆语言对象；系统是可修改的活映像 | 保存-编译-部署-重启断层；开发/运行环境分离 | Oberon（教学维护）/ Squeak、Pharo（活）/ Lisp 机（死） | 低（系统）/ 中（热重载子属性） | **档 3 放弃**（无 POSIX ABI 概念） |
| A.7 | unikernel / library OS | 内核只做「把硬件交给一个应用」 | 特权边界开销与攻击面；通用抽象的错误假设 | MirageOS（活）/ Unikraft（活）/ IncludeOS（停） | 高 | **档 3**（无多进程/无 fork，busybox 无意义） |
| A.7b | WASI / wasmtime 作为 libOS | 一切皆组件与能力（WIT 描述接口） | 跨语言组合的 ABI 碎片；沙箱启动成本 | WASI 0.3 / Wasmtime（非常活跃） | 中 | **档 1**（可作 POSIX 之外的第二应用模型） |
| A.8 | 日志 / 版本化 / 数据库 | 一切皆追加日志或事务 | 崩溃恢复正确性；写放大与元数据锁；构建-运行不一致 | LFS（历史）/ BetrFS（研究）/ NixOS（活） | 高（作为 FS 策略） | **档 1**（CoW+日志在 VFS 之下，busybox 无感） |
| A.9 | Urbit | 一切皆确定性事件日志 + 命名空间 | 状态漂移与不可复现 | Urbit（活但生态极小） | 低（系统）/ 高（重放子属性） | **档 3**（不同计算模型）；**重放日志可档 1 借用** |
| B.1 | 外核 exokernel | 内核只做复用与保护，不做抽象 | 内核替应用做的每一次投机（机制即策略） | ExOS/Aegis（死）；思想由 unikernel/Xen 继承 | 中 | **档 1（内部纪律）/ 档 3（对外哲学）** |
| B.2 | 多内核 multikernel | 每核一个内核 + 核间显式消息 | 共享内存多核的一致性成本与锁竞争 | Barrelfish（基本停止） | 低 | **档 2**（换 SMP 模型；v1 不做 SMP，暂不冲突） |
| B.3 | 框内核 framekernel | 内核只做不可绕过的机制，TCB 显式最小化 | `unsafe` 遍布使 TCB 事实上不可信 | Asterinas（活，Linux ABI 兼容，RISC-V 为 Tier 2） | 中 | **档 1（架构纪律，已证明可兼容 Linux ABI）** |
| B.4 | 分离内核 | 内核只做分区与信息流隔离 | 隐蔽信道；隔离策略不可证明 | MILS（规范）/ seL4（活） | 低（验证）/ 高（分区思想） | **档 1**（分区表化，不破坏 ABI） |
| B.5 | 自虚拟化 / 递归虚拟化 | 内核只做「把硬件切成多台机器」 | 兼容性与迁移的复杂度（非内核 bug 类） | VM/370（z/VM 活）/ Xen（活） | 低（VMM）/ 高（架构直觉） | **档 1**（v1 本就跑在 OpenSBI/VMM 之下） |
| C.1 | Oberon | 系统 = 语言 + 极小内核，活的可修改 | 抽象层数本身；改一行要重启系统 | Project Oberon（教学维护） | 高（学习）/ 0（若目标是 busybox） | **档 3 放弃** |
| C.2 | Lisp 机 | 一切皆 s-expression，活的映像 | 开发环境与运行环境分离 | 全死（Emacs/SBCL 为边缘延续） | 低 | **档 3 放弃** |
| C.3 | Smalltalk / Alto | 一切皆对象，界面即对象宇宙 | 界面是系统的一次翻译（GUI 与真实状态不同步） | Alto（死）/ Squeak、Pharo（活） | 低 | **档 3 放弃**（但「状态查看器」值得偷） |
| C.4 | Web as OS / 一切皆 URL | 一切皆可寻址资源；执行单元是可丢弃沙箱 | 冷启动与状态管理复杂度；可组合性 | Cloudflare Workers（活）/ Component Model（活） | 中 | **档 1（URL 命名空间）/ 档 3（替代 POSIX 模型）** |
| D.1 | 形式化验证 | 内核只做可被机器证明的属性集 | 测试覆盖不到的角落；实现与规范偏差 | seL4（活） | 低 | **档 1**（但成本高，v1 不做） |
| D.2 | 语言即安全边界 | 内核只做调度与通信，安全由类型系统保证 | 越界写导致的内核崩溃；内部资源泄漏 | Singularity（停）/ Theseus、RedLeaf（停）/ OSTD（活） | 中 | **档 1（收敛 unsafe）/ 档 3（要求用户代码同语言）** |
| D.3 | CHERI 硬件能力 | 指针即能力，越界与伪造在 ISA 层不可能 | C/C++ 内存安全 bug 整类 | CHERI（活）/ Morello（原型交付） | 低 | **档 1（若硬件支持）/ 与你 v1 无关** |

**关于「未找到明确的问题消解论证」的条目**：本文中 **A.4 的 QNX 消息传递部分**（其官方文档描述机制但未给出「消灭了哪类问题」的论证）、**A.8 的「OS as a database」子条目**（未找到一手论文）、以及 **A.2 的 Forest 子条目**（未找到可抓取的一手论文全文）——这三处按你的约束明确标注，不代为补充论证。

---

## 第 Y 节 给单人项目的可行性筛选：保留 POSIX 兼容层（busybox 仍能跑）的前提下

分档标准：**新抽象是否要求你改变「busybox 所依赖的那部分 Unix 语义」**。busybox 依赖的最小语义集是：整数 fd、`open/read/write/close/lseek`、`fork/exec/wait`、`brk/mmap`、`getdents64`、`stat`、`pipe`、`dup2`、基本信号（见 [OS制作标准.md](../OS制作标准.md) S5.3）。

### 档 1：可以在 Unix ABI 之上并存（新增抽象，不破坏兼容）

这些思想的共同特征：**它们改的是内核内部的组织方式，或者新增一个与 fd 平行的接口面，而不改变 fd / 进程 / 路径这三件事的语义。** 对 busybox 完全透明。

| 思想 | 具体怎么并存 | 成本 |
|---|---|---|
| **A.3 能力系统（内部）** | 内核所有对象（进程、文件、设备、共享内存）用「能力表 + 引用计数 + 显式派生子集」管理；fd 只是能力表的整数别名。收益：消灭 fd 泄漏、消灭 fd 表并发竞争、为将来做真沙箱留接缝 | 低。这是纯内部重构 |
| **A.4 对象管理器（内部）** | 统一对象头（类型 + 引用计数 + 生命周期回调），文件/进程/设备/管道共用一套创建销毁路径。NT 对象管理器正是这么组织的 | 低 |
| **A.1 Plan 9 命名空间 + 9P** | 在 VFS 之上增加 `bind`/`mount` 的「每进程视图」语义，并实现 9P 客户端（可选服务端）。POSIX 路径解析仍走同一棵 VFS，因此 busybox 无感 | 中。namespace 的复制/共享语义（`rfork` 式）要想清楚 |
| **A.8 日志 / CoW / 事务化元数据** | VFS 之下用写时复制 + 日志式元数据（或全日志结构）。`open/read/write` 语义不变 | 中。但这是**最划算的一档**：直接消灭「掉电后文件系统损坏」 |
| **A.9 的确定性重放日志（子属性）** | 内核把 trap、中断、syscall 序列录成日志，支持确定性重放 | 低–中。对单人项目的调试收益极大 |
| **B.3 框内核纪律** | 把裸指针/内联汇编/unsafe 操作收敛到 `arch` 层与少数模块，CI 机械检查（你的 S4.2 已在做） | 低 |
| **B.4 分离内核（分区表化）** | 把权限与隔离策略写成可审计的表（页表权限位 + 能力表），而不是散落的 if | 低 |
| **B.5 自虚拟化直觉** | 内核接口设计成「硬件接口的超集」，保持可被当作 guest 看待的形状（你已在 OpenSBI 之下） | 低 |
| **D.2 语言即边界（收敛版）** | 同 B.3：不追求语言级证明，只追求「不可信输入只有一条入口」 | 低 |
| **A.7b WASI 作为第二应用模型** | 在 POSIX 进程之外，另开一条「wasm 组件」执行路径 | 高（wasm 运行时本身是大工程），可延后 |

**档 1 的诚实提醒**：这一档里真正「既是新思想又不花钱」的只有四个——**能力式对象表、CoW+日志、确定性重放、unsafe 收敛**。其余要么需要设计决策（namespace 语义），要么需要大量代码（9P、wasm）。

### 档 2：需要替换 Unix 的一个子系统（局部冲突，必须写 ADR）

这些思想会让某个既有子系统的语义改变。busybox 可能仍能跑，但**它的某些假设会失效**，因此每一项都必须走一次 ADR（见 [OS制作标准.md](../OS制作标准.md) S7.4）。

| 思想 | 被替换的子系统 | 冲突点 | ADR 必须回答的问题 |
|---|---|---|---|
| **A.3 能力系统（若改 fd 语义）** | fd 表 → 能力空间 | POSIX 的 fd 是小整数且可被 `dup`、可被继承；能力不可伪造但需要显式派生 | `dup`/`fork` 时的能力传播规则是什么？`/dev/fd/N` 还能用吗？ |
| **A.4 端口化（把 IPC 全部变成端口消息）** | syscall 路径 → 消息路径 | busybox 的 `read/write` 变成消息往返，性能与错误语义都要重定义 | 是否保留一条直通路径给 POSIX？错误码如何映射（消息失败 vs `EINTR`）？ |
| **A.2 单级存储（若只替换存储层）** | VFS 的一致性模型 | `fsync`/`rename` 的原子性承诺来自文件系统，单级存储把它们变成事务边界 | busybox 是否依赖 `rename` 的 POSIX 原子性？你的验收测试怎么覆盖？ |
| **B.2 多内核** | SMP 与共享内存模型 | POSIX 线程共享地址空间是同一片内存；多内核要求显式复制 | v1 不做 SMP，因此**现在不冲突**；一旦做 SMP，这一条会成为最大的架构分叉 |
| **A.5 / D.2 若要求用户程序也安全语言** | 用户态 ABI | busybox 是 C 编译的原生二进制 | 明确写「不采用」，仅保留内核内部纪律 |

### 档 3：必须彻底放弃 Unix 抽象（意味着失去 busybox，必须自造验收标准）

这些思想与「Linux ABI 兼容 + busybox 验收」在**语义层面**不兼容，不是工作量问题。如果你选择其中任何一条作为 v1 主线，**你的 grader 必须自造**。

| 思想 | 为什么与 busybox 不兼容 | 若坚持，需要自造什么验收标准 |
|---|---|---|
| **A.6 Lisp 机 / Smalltalk / C.1 Oberon** | 它们没有「POSIX 进程 + 文件」这套元模型；系统即语言运行时，程序不是独立二进制 | 自造：图像（image）能否自举？能否在运行中替换模块且状态不丢？这是**可演示但难自动化**的验收 |
| **A.7 unikernel** | 没有多进程、没有 `fork`、没有特权边界；busybox 作为「一堆小程序的集合」失去意义 | 自造：单个应用镜像的启动时间、镜像大小、syscall 面审计（可用 `nm` 风格检查，与你 S4.2 同构） |
| **A.9 Urbit（作为整体）** | 完全不同的计算模型与身份体系；不存在 POSIX 进程 | 自造：事件日志重放后状态哈希一致（这是**可自动化**的强验收，值得参考） |
| **C.4 若用 URL 取代路径** | POSIX 路径语义（`.`、`..`、`/`、权限位）与 URL 语义不同构 | 自造：命名空间一致性测试 + 跨机透明访问测试 |
| **A.2 单级存储（作为整体哲学）** | 没有「文件」这个持久单位，`open/read/close` 的语义需要重新定义 | 自造：崩溃一致性测试（断电注入后对象图不变式成立） |

### Y.4 给你的三条硬结论

1. **v1 只允许档 1，且档 1 里只选「零语义代价」的四个**（能力式对象表、CoW+日志、确定性重放、unsafe 收敛）。这四个不需要 ADR，因为它们不改变任何对外语义——这恰好满足你协议里「同时只开一个轴」的纪律。
2. **档 2 的思想全部延后到 v1 之后，且每一项必须先在 ADR 里写清「被替换的子系统 + 冲突点 + 验收方式」**。你标准 S4.1 的特性准入卡正好是为此准备的。
3. **档 3 的思想现在只能作为「阅读材料」**。它们对你的真实价值是：**当你在 v1 的某个子系统上被 Unix 语义卡住时，你会知道那不是你的能力问题，而是这套抽象确实有边界**——Plan 9 的作者自己就写下了它的两处边界（进程创建与共享内存不能映射为文件）。**知道边界在哪，比知道替代方案是什么更重要。**

---

## 6. 引用汇总（按来源类型）

**我实际抓取并阅读的原文（【读原文】）**
- Plan 9 from Bell Labs（9p.io 官方存档）：<https://9p.io/sys/doc/9.pdf>
- The Use of Name Spaces in Plan 9（官方文档存档）：<http://doc.cat-v.org/plan_9/4th_edition/papers/names>
- Exokernel（MIT PDOS 存档）：<https://pdos.csail.mit.edu/6.828/2008/readings/engler95exokernel.pdf>
- The KeyKOS Architecture（MIT 6.828 课程存档）：<https://pdos.csail.mit.edu/6.828/2008/readings/keykos-osr.pdf>

**我实际访问并核实内容的一手页面（【已核实存在】）**
- EROS Single-Level Store 摘要（USENIX 官方）与 ASTERINAS（USENIX ATC '25）、WASI 0.2 发布说明（wasi.dev）、Windows 内核对象管理器（Microsoft Learn）、Genode 官方架构文档、Asterinas Book、Twizzler 项目仓库、Theseus/RedLeaf（USENIX OSDI '20 页面）、seL4 与 Trustworthy Systems 官方页、Barrelfish 出版物页与 2015 项目状态讲演、CHERI（Cambridge）项目页、RISC-V CHERI 规范仓库、Arm Morello 官方页、QNX Neutrino 官方文档、Cloudflare Workers 隔离文档、WebAssembly Component Model 官方文档。

**仅从检索索引确认存在、正文未能抓取（【仅索引确认】）**
Liedtke SOSP 1993（DOI 10.1145/168619.168633）、Härtig 等 SOSP 1997、Mach USENIX 1986（PDF 副本）、EROS SOSP 1999（DOI 10.1145/319151.319163）、Levy 1984《Capability-Based Computer Systems》、Wirth & Gutknecht 1989（DOI 10.1002/spe.4380190905）、LFS TOCS 1992（DOI 10.1145/146941.146943）、BetrFS FAST 2015 与 TOS 11(4)（DOI 10.1145/2798729）、Dolstra 2006 博士论文、MirageOS ASPLOS 2015、Unikraft EuroSys 2021、CHERI IEEE S&P 2024（DOI 10.1109/MSEC.2024.3396701）、seL4 SOSP 2009、Xen SOSP 2003、Lisp Machine Manual（DOI 10.1145/1056737.1056738）、Singularity/RedLeaf。

**明确标注为未找到一手来源的条目**
- A.2 的 **Forest**（Stony Brook）：未找到可抓取的一手论文全文，仅有机构论文列表。
- A.8 的 **「OS as a database」/ KernFS 类工作**：检索到的候选无法确认标题/作者/会议，**本文不给出该子条目的结论**（FoundationDB Record Layer 是数据库层工作，非 OS 抽象层工作）。
- A.6 的 **Alan Kay《The Reactive Engine》官方全文**、**Lisp Machine Manual 的官方托管版本**、**Smalltalk-80 蓝皮书的 Xerox 官方 PDF**：均只找到第三方扫描或转录，已在文中标注为二手/第三方档案。
- A.5 的 **Singularity 与 RedLeaf 的官方论文全文直链**：仅确认了会议收录页与课程转载 PDF。
- A.7 的 **IncludeOS 停止开发的官方声明**：未找到，文中活跃度判断标注为二手观察。
- A.4 的 **QNX 消息传递「消灭了哪类问题」的官方论证**：官方文档只描述机制，未给论证。

> **最后一句实话**：这份清单里没有一个思想是「免费的」。Plan 9、Oberon、Lisp 机、unikernel 都用**放弃兼容性**换来了结构上的优雅，而 Exokernel 与 mach 用**把复杂度搬走**换来了内核的干净。你要做的 v1 是一个兼容系统——**兼容的本质就是承担别人留下的复杂度**。所以这份文档对你真正的用途不是「选一个新范式」，而是：**在你被迫承担这些复杂度的时候，知道它们的来历、边界，以及哪些是你自己选的、哪些是 Unix 替你选的。**
