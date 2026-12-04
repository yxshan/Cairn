# Cairn 总体纲领提示词调研

日期 2026-12-04。研究对象为如何编制总体纲领。主作者复核基线与结论并撰写[可直接使用的提示词](Cairn-总体纲领编制提示词.md)。三位子代理分别核对仓库与阶段依赖、外部架构先例、原提示词与文档治理。

## 编制依据

| 观察 | 对提示词的影响 |
|---|---|
| 项目契约已有使命、范围和 C1–C6，工程标准 S0.1 已规定效力顺序。[ADR-0028](../adr/0028-项目契约与文档分工.md) | 总体纲领负责长期参考架构、依赖门槛和演进，沿用既有契约与 ADR 裁决流程。 |
| 本次读取的 HEAD 是 `3f1a16f`，N2 在工作树中。[项目进度](../项目进度.md) · [N2 工作树 manifest](../v15/n2-raw/acceptance/worktree-manifest.json) | 提示词每次执行重新确认提交、未提交及新增源码，引用证据前校对输入，当前 HEAD 和候选工作树的验收分别陈述。 |
| N1 明确共享 OFD 与单个 fd 的权限和生命周期，区分创建失败与成功后的资源消耗。重复字节曾让旧共享偏移判据失去区分能力。[N1 验收](../v15/N1.md) | 对象建模要写每一步引用所有者、提交点和失败回收。验收给正反对照，例如让独立打开和共享打开在同一序列产生不同结果。 |
| N2 建立实际阻塞与取消，验收覆盖登记窗口、通知、信号以及槽位复用。当前用户批次仍沿用协作调度，信号在 syscall 收尾投递。[N2 验收](../v15/N2.md) | 复用关中断等待及退出清理语义。N3 的外设输入和纯计算前台任务属于后续要界定的场景，不能由 N2 的通过结果推定。 |
| 旧调研已分析项目边界、工作负载和能力模型。[项目边界外部对照](项目边界-外部对照调研-2026-12-04.md) · [OS 契约文档格式](OS项目契约文档格式调研-2026-12-04.md) | 保留全局问题域清单，外部调研按能改变的具体决策选取参考对象，已足够支撑判断的结论直接引用。 |

## 外部一手对照

以下右栏为面向 Cairn 的设计推论。外部机制的行为与保证仅适用于其文档和配置。

| 决策问题 | 外部事实与来源 | Cairn 可使用的判断 |
|---|---|---|
| 句柄权利、在途引用与撤销 | Zircon 文档区分进程里的句柄及其权利和对象本身。其 `zx_channel_write` 在成败两种情况下都消耗传入的句柄。seL4 的 Revoke 操作按派生关系删除后代能力。[Zircon Handles](https://fuchsia.dev/fuchsia-src/concepts/kernel/handles) · [Channel write](https://fuchsia.dev/reference/syscalls/channel_write#description) · [seL4 CNode API](https://docs.sel4.systems/projects/sel4/api-doc.html) | 把对象回收、关闭一份权威和撤销派生权威分别决策。Cairn 队列附件遵循 N1 的提交与释放协议，借用对照系统的分析维度即可。 |
| Linux 兼容边界 | Starnix 将 Linux syscall 翻译到 Fuchsia 子系统，文档说明可用同一用户态测试程序对照 Linux 和 Starnix。[Starnix 概览](https://fuchsia.dev/fuchsia-src/concepts/starnix) · [Starnix 验证方法](https://fuchsia.dev/fuchsia-src/concepts/starnix/kernel) | 先按目标二进制与场景记录 ABI、错误码与授予检查。参考测试方法足以改进当前适配，日后有实际兼容层迁移需求再评估放置位置。 |
| 文件身份与打开引用 | Linux VFS 文档区分路径查找使用的 dentry、文件对象的 inode，以及通过 fd 访问的打开文件对象。[Linux VFS](https://docs.kernel.org/filesystems/vfs.html) | N4 需要定义改名、删除、重建与已开句柄之间的关系，并将存储表示封装在文件系统内。Linux 的术语和分工提供对照，Cairn 的文件身份语义由相应 ADR 决定。 |
| I/O 完成与持久化 | Virtio 1.3 §5.2.5–5.2.6 根据 FLUSH/WCE 协商、缓存状态或 flush 完成说明写入稳定性条件。[OASIS Virtio 1.3](https://docs.oasis-open.org/virtio/virtio/v1.3/virtio-v1.3.html) | 在 N4 先界定设备和文件系统两层完成条件，明确数据及目录元数据覆盖范围。N5 用私有数据卷验证真实文件变化跨正常重启，旧启动计数只能证明既有块设备测试中的那条路径。 |

以上工作包含资料核对和规划判断。现有 N1/N2 通过记录取自仓库，本次执行文档专项检查，未新增内核运行时验收。
