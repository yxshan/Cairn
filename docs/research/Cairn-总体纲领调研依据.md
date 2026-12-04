# Cairn 总体纲领调研依据

2026-12-04。对应[总体纲领](../OS_BLUEPRINT.md)。三项并行调研分别核对 N3、N4–N5、N6 与 Linux 兼容。主作者结合仓库实现、现行契约和一手对照形成路线。结论按实际证据区分既有行为、静态差异与候选选择。

## 1. 基线与保留决定

实际 HEAD 是 `3f1a16f`。N2 的新增实现与证据位于工作树。其源文件摘要与[工作树 manifest](../v15/n2-raw/acceptance/worktree-manifest.json) 的 176 个条目一致。本次使用仓库已有验收，未运行新的内核验证。N1 的共享偏移、双侧所有权和失败路径，N2 的 Blocked、通知与取消，按各自报告所列配置和覆盖范围继续复用。旧阶段的试验、设计草案和运行证据继续原位归档。[N1](../v15/N1.md) · [N2](../v15/N2.md) · [历史索引](../history/README.md)

当前没有支撑更换宏内核形态、C++ 工程模型、参考平台、能力实现、调度框架、virtio 驱动或整个文件系统的证据。明确采用的后续变化是接入终端、扩展 fs 对象边界、定义设备完成、增加持久卷与受限启动。开发时先做局部适配，较大变更须有已定位的问题、候选收益、回退和复验方案。

## 2. N3 终端与前台控制

| 路径与事实 | 后续工作依据 |
|---|---|
| `seed_stdio` 填入 0/1/2 真 fd。终端读直接 EOF，写使用 Console 分支，poll 的 Console 就绪为兼容值。 | 推荐用已有 `CharDevice` 的读写概念建立一个终端对象。控制属性与前台归属的授权单独裁决，普通继承的读写能力和受控前台交接分别验证。[proc](../../src/proc/proc.cpp) · [fd syscall](../../src/syscall/syscall_fd.cpp) · [制作标准 S3.7](../OS制作标准.md) |
| 当前 TCGETS 写合成属性，TCSETS 校验缓冲后返回成功。查询前台返回调用者 PID，设置前台是占位。 | 只支持实际保存和生效的设置。RISC-V Linux 的旧 `termios` UAPI 与本地 60 字节 stub 存在布局差异，按固定 BusyBox 调用和用户缓冲哨兵确定边界。[ioctl](../../src/syscall/syscall_misc.cpp) · [Linux v6.18 asm-generic termbits](https://raw.githubusercontent.com/torvalds/linux/v6.18/include/uapi/asm-generic/termbits.h) |
| dtb 记录了 QEMU virt 的 NS16550a 与 IRQ。现有 console 为 SBI 输出，N2 已具有周期定时器与等待钩子。 | 在参考机比对 UART RX IRQ 与有界 MMIO 定时采集。定时采集若满足预先约定的输入突发、时延与公平性，可以先交付。IRQ 或中断上下文只做有界采集、状态更新与通知，固件调用按 SBI 接口约束安排。[平台实测](../abi/offline-facts.md) · [SBI Interface](../../include/kernel/arch/sbi.hpp) · [ADR-0030](../adr/0030-等待唤醒与取消协议.md) |
| 用户批次当前不打开持续抢占。信号在 syscall 收尾投递。计时中断已有处理路径。 | 纯计算任务没有 syscall 交付点，且可能长期占据 CPU。推荐以 U 态中断返回时检查前台中断为局部候选，先验证寄存器、地址空间、退出及组身份，避免影响内核临界区，再决定是否需要限制性交互调度。阻塞成员仍通过 N2 取消。[调度](../../src/sched/sched.cpp) · [trap](../../src/arch/riscv64/trap.cpp) · [syscall](../../src/syscall/syscall.cpp) |
| 固定 BusyBox 有进程组相关符号迹象。上游 ash 有父子两侧协调进程组及前台的路径。 | 固定镜像上的反汇编与上游源码只能缩小取证范围，首个 N3 探针应采集真实交互调用。若启动子进程在 exec 前也发出前台设置，只在受权 shell 发起的启动阶段按目标组限制委托，或由 shell 侧收敛调用，核对控制 fd 的 CLOEXEC、组代数以及不执行 exec 的内建子进程的委托失效。另以真实轨迹检查行编辑是否临时改变 ICANON/ECHO/ISIG。[BusyBox 1.36.1 ash](https://github.com/mirror/busybox/blob/1_36_1/shell/ash.c#L5019-L5033) · [BusyBox lineedit](https://github.com/mirror/busybox/blob/1_36_1/libbb/lineedit.c#L2323-L2383) |

Linux 把字节接收与处理回显、控制字符及信号的行规程分开。seL4 通知展示事件状态与等待者状态分立。Cairn 可复用两项职责划分，采用适合单终端的有界实现，保持设备无 sched 依赖。[Linux TTY](https://docs.kernel.org/driver-api/tty/index.html) · [seL4 Notifications](https://docs.sel4.systems/Tutorials/notifications.html)

### 首条验证路径

选择专用的交互引导配置，启动当前 BusyBox，观察提示符后输入带退格的命令，核对最终输出。通过单独的串口控制通道发送字节，避免宿主终端信号替代访客 Ctrl-C。接着运行包含阻塞者和无 syscall 计算者的前台任务，检查默认且未屏蔽 SIGINT 的双方停止并可输入下一条。分别观察屏蔽、忽略和自定义处理器，并以非前台成员确认没有误终止。测有或无积累内容的 Ctrl-D、无输入的真实 Blocked、配置读回、终端权利差异及控制权未随普通 stdio 泄漏。最后运行已有 V14/N1/N2 回归。

## 3. N4–N5 文件与存储

| 路径与事实 | 后续工作依据 |
|---|---|
| fs 已统一部分尺寸、时间及读操作，syscall 中还有后端分支。overlay 删除清除槽位，目录身份部分由路径枚举反查。 | 扩展既有 fs 接缝，一次迁移一个旧调用族。先确认合法存活引用，包括能力槽、OFD、在途消息及目录能力。给对象身份与目录名独立生命周期和防复用规则。旧打开引用在删名后是否误回收是待行为验证项。[fs Interface](../../include/kernel/fs/fs.hpp) · [fs](../../src/fs/fs.cpp) · [overlay](../../src/fs/overlay.cpp) · [文件 syscall](../../src/syscall/syscall_fs.cpp) |
| rename 的现有范围以父路径比较，append 有取打开时大小的行为。 | 新 `/data` 根据两个已授权父目录的卷身份判定同卷与 EXDEV。用同卷跨目录、跨卷两种正反对照。追加测试至少用两个独立打开交错写入，检查按每次写入的 EOF 语义。旧 RAM 行为扩展独立准入。[rename/open 路径](../../src/syscall/syscall_fs.cpp) |
| S3.7.4 已裁决设备 `blk_flush` 用 Write 权。现驱动的同步读写完成来自 DMA 往返，公开 Interface 没有实现持久化提交。 | 先明确协商、缓存和设备状态再选择可证写穿或标准 FLUSH。建议首版使用有权限的卷同步作为最小约定，提交所承诺的文件与目录状态并传播设备错误。遇到超时，待确认上次设备请求已停止或复位，再复用共享请求缓冲。[块设备 Interface](../../include/kernel/dev/blk.hpp) · [virtio](../../src/dev/virtio_blk.cpp) · [ADR-0017](../adr/0017-接口形状的七条裁决.md) |
| 目前引导无条件调用 V12 的 `verify_blk`。读不到有效超块时视作新盘，随后 `store_super` 写 LBA 0。 | **挂接用户数据盘前，隔离这一写入自检。** 原 V12 保留在专用测试模式或验收盘。用户盘先只读识别，未知格式、超块读取失败或检测到不一致时零写回。独立私有盘通过前后摘要与块写观察验证。[引导](../../src/syscall/boot_seq.cpp) · [自检](../../src/syscall/boot_selftest_fs.cpp) · [LBA 定义](../../include/kernel/dev/blk.hpp) |

Linux VFS 展示了名字映射、底层对象和打开引用的区分。Virtio 1.3 §5.2.6.2 明确稳定写依赖协商和写缓存条件，或写完成后追加并完成 FLUSH。QEMU 可配置忽略 flush 的缓存模式，因此测试记录需要绑定宿主块设备参数。Cairn 先采用固定卷路由和有限的对象接口。 [Linux VFS](https://docs.kernel.org/filesystems/vfs.html#the-file-object) · [Virtio 1.3](https://docs.oasis-open.org/virtio/virtio/v1.3/virtio-v1.3.html) · [QEMU 块设备参数](https://www.qemu.org/docs/master/system/qemu-manpage.html)

格式候选沿用既有调研中的有界、带版本的简单 inode 风格布局，目录项指向对象号。先测该布局的目录、分配回收和检测成本，再以 ADR 决定版本、编码、容量、文件和名字上限、显式制盘、拒绝策略与离线导出。内存快照可作一次性数据流试验。需要与宿主直接交换卷或某个成熟格式能显著减少维护时，再比较移植该格式。磁盘元数据的内容须校验，uid/gid 的存盘语义独立于 Cairn 的权威。 [既有存储调研](Cairn-项目边界与开发契约-2026-12-04.md)

N5 使用专用镜像走两趟正常启动/关闭。在第一趟执行有确定内容的目录与文件变更，再显式同步。第二趟检查完整字节、文件长度、目录及旧名消失，使用现有 BusyBox `sh` 读取保存脚本，另检查 `/tmp` 的易失约定。用不同镜像覆盖未知格式、满盘与 I/O 错误。V12 跨 QEMU 重启记录证明旧块测试，`make test` 的定时停止方式和计数器各自保有原用途。 [块设备历史验收](../v1/verify/V12.md) · [现有配方](../../Makefile)

## 4. N6 初始授权和 ABI

现有 clone 能继承能力与 fd，只有成功创建才消费地址空间等资源，N1 已固定 OFD 与 fd 引用关系。已有 cap limit/get 可用于衰减和诊断。受限启动另定义明确授予集，继承已有 fork 语义。建议由持有 `Process::Spawn` 的主体选择映像和资源，验证授予来源和父方能力的子集约束，再发布可运行的子进程。继承与派生按既有规则，`Transfer` 继续约束 IPC 转交。让固定 BusyBox 的同一静态构建以已打开的标准输入输出完成实际任务，另让探针按宽窄授予比较返回值、内容、副作用与失败回收。 [clone/wait](../../src/syscall/syscall_proc.cpp) · [进程与继承](../../src/proc/proc.cpp) · [能力扩展](../abi/extensions.tsv)

两处在接受受限启动前需核对的源码差异，先沿用既有裁决为目标：

| 观察 | 处置与通过条件 |
|---|---|
| `Nr_execve` 在读入路径后直接走 fs open 与 entry_span。该分支没有显式检查 `File::Execute`，与 ADR-0017 X8 有差异。 | 在 N4 统一对象访问时记录迁移接缝，在声称受限执行前完成授权对照。保持现有加载、参数、环境和 CLOEXEC 成功提交行为，用能执行与拒绝执行两侧检查。 [execve](../../src/syscall/syscall.cpp) · [ADR-0017 X8](../adr/0017-接口形状的七条裁决.md) |
| 当前 wait4 使用父子关系扫描，与 S5.3 的 Process 权威约定需要逐条对照。 | 在 N6 明确命名关系与等待权之间的契约，基于对应权威验证可等和不可等情形。保留已验证的 wait 状态和回收规则。 [wait4](../../src/syscall/syscall_proc.cpp) · [制作标准 S5.3](../OS制作标准.md) |

这些是代码路径与规范的静态比较。涉及进程隔离的具体行为与影响范围需要独立验收。FreeBSD 的 capability mode 可用于对照全局命名权与单个 fd 权利的区分，Genode 的父级资源授予可用于对照初始清单。Cairn 的首个可用场景由现有对象和一份有限授予集支撑。 [FreeBSD cap_enter](https://man.freebsd.org/cgi/man.cgi?query=cap_enter&sektion=2) · [Genode init](https://genode.org/documentation/genode-foundations/26.05/system_configuration/The_init_component.html)

兼容基线的 `user/busybox` 为 RISC-V64 小端、静态 ELF，SHA-256 为 `8ab4863abdfdb5b997fc770ee57a8e03e2f5f957af82013c8275b4d5fe568481`。现有验收绑定具体流程与输入。支持扩展给出场景变化、真实依赖和授权效果。Starnix 的同一测试程序在两个系统上对照可复用。独立运行环境是日后有足够程序需求时的候选，需要另行证明收益与维护能力。 [本地 ABI 资料](../abi/README.md) · [Starnix 测试](https://fuchsia.dev/fuchsia-src/development/starnix/writing_and_running_starnix_tests)
