# ADR-0033 单终端前台进程组与 SIGINT

状态：已接受。日期：2026-12-05。适用于 N3.3，补充 [ADR-0032](0032-单串口终端属性与交互入口.md)。

## 背景

固定版 BusyBox `ash` 启用作业控制后查询自己的进程组，以 `setpgid` 建立管道组，用终端 ioctl 把组设到前台，结束后切还 Shell。它打开 `/dev/tty` 失败时会复制继承的 stderr。N3.2 的占位前台组会让启动反复查询，退出时也无法区分管道和其他进程。[BusyBox 1.36.1 `ash`](https://github.com/mirror/busybox/blob/1_36_1/shell/ash.c#L3896)

## 决策

- 每个引导进程建立独立会话与进程组；`clone` 继承这两项，`execve` 保留。引导显式把单串口绑定到交互会话，并把该 Shell 的组设为前台。`getpgid` 可查询自己；查询直接子进程须持目标 `Process::Wait`。`setpgid` 须持自身或直接子进程 `Process::Signal`，限定同会话，能加入存在的组或以目标自身 PID 建新组。成功 `execve` 后拒绝父进程再移动该子进程。会话首进程只允许幂等确认自己的组。仍被组、会话或亲子记录引用的 PID 保留到引用消失。
- 增加 `CharDevice::Foreground` 专属权利，交互引导只在 fd 2 上与 Write 一同授予。它使用既有复制、继承和收窄规则，无 Transfer。`TIOCGPGRP` 需持该会话终端的 Read、Write 或 Foreground；`TIOCSPGRP` 单独要求 Foreground，且目标须为该会话内仍有活成员的组。拒绝不改变绑定。`TIOCSCTTY` 和 `TIOCNOTTY` 返回 `EOPNOTSUPP`。交互 Shell 的既有继承策略可继续把 Foreground 带给其子进程，受限启动须收窄或不授予它。
- 有控制终端时，只有当前前台组内持 Read 的进程可读键盘。后台读返回 `EIO`，已登记的等待会在前台或组改变时重查。串口输出仍按 Write。终端生命周期解绑时清除前台；组长先退出时，组身份保留到其最后一份记录释放。
- `termios` 增加 `ISIG` 与 `VINTR`，交互初值为启用、字节 `0x03`。设备识别时清掉待输入，并向组合根报告中断事件。前台组在同一关中断现场被解析，SIGINT 发给其所有活成员，唤醒按 N2 的信号取消协议登记的等待。`kill(pid, sig)` 继续走单目标 `Process::Signal`；组广播没有暴露成用户态 `kill` 授权。
- 接收仍使用有界 256 个槽，分别记行尾与 EOF，可同时保存多条已提交记录。`ISIG` 生效时，即使队列已满仍采样控制字节，超量普通输入丢弃。按行读遵守行界与一次性 EOF，原始模式保留字节语义。退出行编辑后 BusyBox 恢复 `ISIG`，交互启动采用 `sh -i`。
- 交互启动启用现有定时调度。信号投递发生在首次进入 U 态、完成 syscall 或从 U 态中断返回的安全边界。纯用户态运行无须额外系统调用即可响应 SIGINT。来自内核的中断返回不改用户帧。

## 后果

以真实 UART 和宿主前台终端验收。覆盖阻塞管道、纯计算管道、组长先释放、对无权换组的拒绝、后台读拒绝，以及前台结束后 Shell 继续操作。当前限于一个控制终端及最小作业控制，`setsid`、PTY、停止/继续、`rt_sigsuspend` 驱动的完整后台 `wait` 和按组的 `wait4` 另行准入。进程调用编号沿用 [Linux RISC-V 通用 ABI](https://raw.githubusercontent.com/torvalds/linux/v6.12/include/uapi/asm-generic/unistd.h)，权限边界以本 ADR 为准。
