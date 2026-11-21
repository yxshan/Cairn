# ADR-0025：`SCM_RIGHTS` 的拒绝语义（`Transfer` 闸门对用户态可见）

- **状态**：已接受（2026-11-21）
- **影响条款**：**S5.3**（`sendmsg` 的拒绝语义）、**S5.4**（fd 语义表旁注）、**S6.8**（验收判据自检）
- **依据（本项目一手）**：`src/ipc/channel.cpp:137`（闸门实现）、`src/syscall/boot_seq.cpp` 的
  `verify_channel` 第 3/4 项（内核侧自测）、`docs/adr/0012-fork继承的闸门.md`（途径正交）
- **未核实**：Linux 在 `SCM_RIGHTS` 拒绝时到底回哪个 errno（`EPERM` / `EINVAL` / `ETOOMANYREFS`）
  —— **本轮没有取一手证据**，故本 ADR 不声称"与 Linux 一致"，只声称"与本项目的 `-EPERM` 约定一致"
  （那个约定来自 ADR-0024 §3.5：能力层的拒绝一律 `-EPERM`）。

---

## 一、背景：闸门存在，但对用户态不可见

`Transfer` 的闸门**早就实现了**，不是缺功能：

| 位置 | 内容 |
|---|---|
| `include/kernel/ipc/channel.hpp:43` | `No_transfer` —— "附带的能力没有 `Transfer`（参见 ADR-0012 的闸门）" |
| `src/ipc/channel.cpp:137` | `if (!sp.has_generic(msg.cap, lib::Generic::Transfer)) { … No_transfer … }` |
| `src/syscall/boot_seq.cpp` `verify_channel` 第 3 项 | 附一个只有 `Duplicate` 的能力 ⇒ 必须被拒 ⇒ 且**源能力必须还在** |
| 同上 第 4 项 | 带 `Transfer` 的可以送出 ⇒ **移动语义**：源槽位作废 |
| `docs/OS制作标准.md:141` | 途径 ③（通道接收）的闸门就是 `Transfer` |
| `docs/adr/0012` §2.1 | 继承（途径 ①）**不要求** `Transfer` |

**真正的缺口在 syscall 边界**（`src/syscall/syscall_ipc.cpp` 的 `do_sendmsg`）：

```cpp
const auto r = ipc::send_at(proc::space_of(me), d.value().cap, msg);
if (!r.has_value()) { }            // 空块（历史残留）
if (!r.has_value()) { }            // 同上
return static_cast<lib::i64>(r.has_value() ? msg.w0 : static_cast<u64>(-11));   // -EAGAIN
```

**所有** `send_at` 的失败都被压成 `-EAGAIN` ✗ —— 包括 `No_transfer`。

**⇒ 后果**：用户态拿到 `-EAGAIN` 时**无法区分**"队列满，等一会儿再发"与
"这份能力本来就不许交出去" ✗。前者重试有意义，后者重试一万次也一样 ✗。
**闸门在语义上生效、在接口上不可见** —— 这正是 ADR-0012 想立的那道闸门"看起来在、实际用不上"的形态。

## 二、决策

### 2.1 `send_at` 的失败逐一映射，不再统一压成 `-EAGAIN`

| `ipc::Err` | `sendmsg` 返回 | 理由 |
|---|---|---|
| `Would_block` | **`-EAGAIN`** ✓ | 队列满，重试有意义（现有行为，保留）|
| **`No_transfer`** | **`-EPERM`** ✓ | **能力层的拒绝一律 `-EPERM`**（ADR-0024 §3.5 已立的约定），重试无意义 |
| `Bad_handle` | **`-EBADF`** ✓ | 槽位无效／不是通道 ⇒ 这个 fd 不能用于发 |
| `No_such_cap` | **`-EBADF`** ✓ | 附带的能力不存在 ⇒ 同上 |
| 成功 | `msg.w0`（现有行为）| 不变 |

**为什么不用 `ENOTCAPABLE`**：该 errno 不在 Linux 的 errno 表里（ADR-0024 §3.5 已登记为长期偏离），
而我们与 busybox 共享 errno 编号 ⇒ 一个 Linux 上不存在的值会被 libc 层面当成未知错误。
**本 OS 的选择是：能力层的拒绝一律 `EPERM`，语义靠日志与文档补，不靠 errno 编号创新。**

### 2.2 拒绝不得留下半状态（写成契约，不是新行为）

**已成立**（`channel.cpp` 里 `release(msg.cap)` 在闸门**之后**）⇒ 本 ADR 只是把它**写成契约**：

> 被拒的 `sendmsg` 之后：**源 fd 仍然可用**、**源槽位没有被消耗**、**消息没有入队**。

这一条必须有判据（见 §四），因为它正是"失败路径改状态"这类缺陷的典型形态（S6.8 第二条自检）。

### 2.3 `Duplicate` 在 v1 **设计上不执行**（不是"忘了"）

| 操作 | 要不要 `Duplicate` | 理由 |
|---|---|---|
| `dup` / `dup3` | **不要** ✓ | 同一主体给同一份权威再加一个名字，**不产生新权威**（C3 单调）|
| `fork` / `clone` 继承 | **不要** ✓ | 途径 ①，与途径 ③ 正交（ADR-0012 的全部论点）|
| `SCM_RIGHTS`（途径 ③）| **要 `Transfer`** ✓ | 唯一真正"交给别的执行体"的出口 |

**为什么不两个都执行**：`Transfer` 已经在出口处管住"发出去"这件事 ⇒
在入口处再要求 `Duplicate` 不会多挡住任何一种攻击，只会让**收窄过通用位的 fd 连 `dup`/`fork` 都做不了**
⇒ 直接破坏 POSIX 兼容（busybox 的 `sh` 到处 `dup`/`fork`）。

**⇒ 通用位在 v1 的语义收敛成一句**：**`Transfer` 只闸门 `SCM_RIGHTS`；`Duplicate` 不执行。**

## 三、被否决的方案

| # | 方案 | 否决理由 |
|---|---|---|
| 1 | 两个通用位都执行 | 见 §2.3：不增加防护，只破坏兼容 |
| 2 | `No_transfer` 用 `-ENOTCAPABLE` | 见 §2.1：不在 Linux errno 表，libc 层会当成未知错误 |
| 3 | 只在 `ipc` 层返回 `No_transfer`，syscall 层继续压成 `-EAGAIN` | 用户态看不见 ⇒ 闸门事实上不存在（就是本 ADR 要修的病）|
| 4 | 在 `sendmsg` 里**先去查 `Transfer` 再发** | 重复实现：闸门已经在 `send_at` 里，且那里的检查与"消耗源槽位"是同一条路径，分开写会出现两处不一致 |

## 四、测试（判据侧，必须能失败）

`user/b3.cpp` 增加三条（编号与文案以实际为准）：

1. **正对照**：随消息附一个**带 `Transfer`** 的能力 ⇒ `sendmsg` 成功。
2. **负对照**：把那个能力的**通用位收窄成 0**（只留专属权利）⇒ `sendmsg` **必须回 `-EPERM`**
   （精确值，不写 `< 0` —— S6.8 第三条：对着真实调用方实际做的事）。
3. **失败不改状态**：负对照之后，那个 fd **仍然可用**（`fstat` 或 `cap_rights_get` 仍成功）。

**双向变异**（缺一不可）：
- **A**：把闸门改成查 `Duplicate`（或删掉）⇒ 第 2 条必须红。
- **B**：不改实现 ⇒ 第 1 条必须绿（证明没有一律拒绝）。

## 五、不变式（写给后人）

1. **通用位当前唯一执行点** = `SCM_RIGHTS` 发送路径的 `Transfer`。
2. **`Duplicate` 不执行是设计**，不是待办；要启用它必须**先改本 ADR 与 ADR-0012**。
3. 操作类检查**不得**要求通用位（ADR-0024 的修订与本 ADR 的 `send_at` 分类共同确定：
   18 处 `usable_raw` 里 16 处操作类传 `0`、1 处本来就是 `0`、1 处（`channel.cpp:133`）是"发送方槽位覆盖消息声明"
   的双重校验，不是操作检查）。
4. **`sendmsg` 的拒绝语义**：`-EAGAIN` 只表示"稍后再试"，`-EPERM` 表示"这份能力不许交出去"。
