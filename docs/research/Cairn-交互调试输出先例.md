# Cairn 交互调试输出先例

2026-12-06 · 源码基线 `613c974`。本文记录外部设计参照和对 Cairn 的推论，交互入口以[终端使用说明](../v16/交互终端输出.md)为准。

| 先例 | 文档明确的行为 | Cairn 可借鉴的做法 |
|---|---|---|
| Linux `printk` 和 `dmesg` | `printk` 消息进入环形缓冲，控制台用 `console_loglevel` 决定即时显示的优先级。`dmesg` 可按级别筛选或跟随新增消息。 | 控制台保留命令结果与需立即处理的故障，调试窗口可按需回读和跟踪。[Linux 内核文档](https://docs.kernel.org/core-api/printk-basics.html) · [util-linux `dmesg` 手册](https://github.com/util-linux/util-linux/blob/master/sys-utils/dmesg.1.adoc) |
| Linux 事件跟踪 | 各事件类型可依据记录字段筛选，符合条件的事件进入跟踪输出。 | 复用已有事件类型，例如 `Boot`、`Switch`、`Fault`、`Panic`。让宿主选择感兴趣的类型，显示能从记录准确解读的字段。[Linux Event Tracing](https://docs.kernel.org/trace/events.html#event-filtering) |
| macOS 统一日志 | `Logger` 可为消息提供子系统、类别和级别。Console 可按进程、消息类型或关键字筛选，常用筛选可保存。 | 让来源和事件名称容易扫描，单独决定记录哪些数据及向操作者显示哪些数据。Cairn 当前已有事件类型，可先直接使用。[Apple Logger](https://developer.apple.com/documentation/os/logger?language=objc) · [Apple Console 搜索指南](https://support.apple.com/en-uz/guide/console/cnslbf30b61a/mac) |

Cairn 已有两路诊断。`KERNEL_LOG=1` 让例行内核文本在交互串口可见。结构化事件另经 virtio-serial 尽力镜像到宿主文件，核对近期事件现场可读取内核环形缓冲。QEMU 支持用独立的字符设备文件后端捕获该输出。因此可以先在宿主改进事件视图，并让关键错误继续直接上屏。应用也可能输出 `[m0]`，按这一前缀从交互串口识别内核日志会混淆来源。[ADR-0041](../adr/0041-交互终端输出与内核诊断.md) · [Cairn trace 接口](../../include/kernel/dev/trace.hpp) · [QEMU 字符设备选项](https://www.qemu.org/docs/master/system/invocation.html#character-device-options)
