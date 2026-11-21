# ADR-0026：`openat` 的实际授予 = 派生上限 ∩ 请求的访问模式

- **状态**：已接受（2026-11-21）
- **影响条款**：**S3.7.4**（派生基线补"实际授予"一列）、**S5.4**（fd 语义表的旁注）
- **依据（本项目一手）**：`src/syscall/syscall_fs.cpp` 的 `openat_existing` / `openat_create`、
  `include/kernel/fs/fs.hpp` 的 `File_obj::R` 与 `File_read_only` / `File_read_write`、
  `docs/adr/0014-Dir的派生基线.md`（上限表本身）、`docs/adr/0024-句柄的权利衰减.md`（收窄语义）

## 背景

ADR-0014 的派生基线给的是**上限**（"持有这些目录权利时，最多能派生出什么"），
S3.7.4 的表格标题也是「权利上限」。但实现把**上限当成了实际授予**：

```cpp
const bool can_write = p.p_write;              // 父目录有没有 Dir::Write
const u64 fd = can_write
    ? install_fd<File_obj, File_read_write>(…)  // 0x3F：含 Write 与 Truncate
    : install_fd<File_obj, File_read_only>(…);
```

⇒ 只要父目录有 `Dir::Write`，**`open(path, O_RDONLY)` 也会拿到可写能力** ✗。

这不是提权（父目录有 `Dir::Write` 本来就能请求写能力），而是**给多了**：
**授予应当与请求取交集**。它同时违反两条：

1. **最小权限**：请求只读，却拿到写权限；
2. **POSIX**：`open(path, O_RDONLY)` 之后的 `write` 必须失败。

`openat_create` 有同一形状的问题：新建对象时一律授予 `File_obj::full()`（0x3F），
不看请求的访问模式。

## 决策

**`openat` 授予的权利 = 派生上限 ∩ 请求的访问模式。**

三种访问模式的映射（与 `fs.hpp` 的 `File_obj::R` 位序一致）：

| 访问模式 | 实际授予 | 说明 |
|---|---|---|
| `O_RDONLY`（0） | `{Read, Seek, GetAttr, Execute}` | 即 `File_read_only`（0x0F） |
| `O_WRONLY`（1） | `{Write, Truncate, Seek, GetAttr}`（0x36） | **不含 `Read`**；也不含 `Execute`（执行不是写模式能做的事） |
| `O_RDWR`（2） | `{Read, Write, Truncate, Seek, GetAttr, Execute}` | 即 `File_read_write`（0x3F） |

访问模式是 `O_ACCMODE`（低 2 位）；`acc == 3` 已经是 `-EINVAL`（既有行为，不变）。

**`Seek` 与 `GetAttr` 在三种模式里都给**：它们是元数据操作，POSIX 允许在只写 fd 上
`lseek` 与 `fstat`。

### `O_APPEND`

**不影响授予的掩码**。POSIX 的 `O_APPEND` 只影响"写从哪开始"，
不改变"这个 fd 能不能写"——那是访问模式的事。实现上它继续只用于设置初始偏移。

### `O_TRUNC`

**表示截断意图，因此要求写授权**：`O_TRUNC` 与"没有 `Dir::Write`"同时出现时回 `-EACCES`。
它与 `O_RDONLY` 同用属于 POSIX 未定义行为，本项目不额外报错，
**但截断这个动作本身仍然要先拿到写授权**（否则就是一个"不写也能改文件"的口子）。

### `O_PATH`

**不支持**（本项目没有这个旗标）。若将来引入，它应当授予**零数据权利**，走另一条 ADR。

### errno 的分工

**按"发生在哪个阶段"分**，而不是按"哪个权利"分：

| 情形 | errno | 依据 |
|---|---|---|
| **`openat` 阶段的授权拒绝**（缺 `Dir::Write` / `Dir::Create` / `Dir::Lookup`） | **`-EACCES`（-13）** | POSIX：`open` 因权限失败就是 `EACCES` |
| **已打开的 fd 上，这条方向没有权利**（缺 `File::Read` 或 `File::Write`） | **`-EBADF`（-9）** | POSIX：`read`/`write` 在"不是该方向打开"的 fd 上回 `EBADF` |
| 存储只读（归档条目上的写意图） | `-EROFS`（-30） | POSIX |
| `lseek` / `fstat` / `getdents64` 的权利拒绝 | `-EACCES`（-13） | **无 POSIX 对应物**（POSIX 里 `lseek`/`fstat` 不因"权限"失败），按能力层默认值 |

**注意 `read` 与 `write` 必须同值**：修正之前 `read_file` 回 `-EBADF`、`write_file` 回 `-EACCES`
——**同一个"这条方向没有权利"却有两个答案**。本 ADR 统一为 `-EBADF`（`write_file` 改），
理由见下。

**为什么不是 `EACCES`**：一旦 `open` 的授予按访问模式收窄，"以 `O_RDONLY` 打开"与
"写权利被 `cap_rights_limit` 收窄掉"在能力模型里**是同一件事**（权利不在），
只能共用一个值。而前一种正是 POSIX 明文规定回 `EBADF` 的情形，且 `read` 早就这么做了。

**如实登记的偏离**：POSIX 没有"收窄"这个概念，所以"收窄后 `write` 回 `EBADF`"是
本项目的选择（把"这条方向没有权利"统一说成 `EBADF`），不是 POSIX 要求。

## 被否决的方案

| 方案 | 为什么不选 |
|---|---|
| **不动，靠调用方事后 `cap_rights_limit` 收窄** | 把"最小权限"的责任推给调用方；而 `open` 的访问模式**本来就是调用方表达的意图**，忽略它才是缺陷 |
| **按上限授予，但 `write` 时再看 `O_APPEND`/打开模式** | 需要在 fd 表里额外存"打开模式"，等于**第二处真相**；能力模型里"能不能写"应当由权利决定 |
| **`O_TRUNC` + `O_RDONLY` 直接回 `-EINVAL`** | 会改变既有判据 `openat(O_TRUNC) == -EROFS` 的期望（那条测的是存储只读这道边界）；POSIX 对此是未定义行为，没必要为此改动既有语义 |
| **把"实际授予"写进 S3.7.4 的上限表** | 上限与实际授予是**两层**：上限约束"最多能给什么"，实际授予再与请求取交集。合成一张表会让读者以为上限就是授予 |

## 不变式

1. **授予 ⊆ 上限**：任何 `openat` 得到的文件能力，其权利掩码是该派生路径上限的子集。
2. **授予 ⊆ 请求**：`O_RDONLY` 得到的 fd **没有** `Write` / `Truncate`；`O_WRONLY` 得到的 fd **没有** `Read`。
3. **上限仍然生效**：父目录没有 `Dir::Write` 时，`O_WRONLY` / `O_RDWR` 一律 `-EACCES`（既有行为，不变）。
4. **`cap_rights_limit` 的收窄语义不变**：它继续只在原权利基础上做单调收窄（ADR-0024）。

## 后果

- `open(O_RDONLY)` 之后 `write` 失败（`-EACCES`）；`open(O_WRONLY)` 之后 `read` 失败。
- 既有判据 `cap: 收窄后 write` 需要改成**在一个真正可写的 fd 上**测收窄
  （原来它开的是只读 fd，改完之后"不收窄也写不了"，那条判据会变成**空判据**）。
- S3.7.4 的派生基线表补一句旁注：上限之外还有"实际授予 = 上限 ∩ 请求"这一层。
- 新增判据覆盖：`O_RDONLY` 后写拒、`O_WRONLY` 后读拒、`O_RDWR` 读写皆成（正对照）。

### 因本 ADR 而改变期望值的判据（逐条）

| 判据 | 改前期望 | 改后期望 | 依据 |
|---|---|---|---|
| `b3: cap: 收窄后 write` | `-EACCES(-13)` | `-EBADF(-9)` | 本 ADR 的 errno 分工：已打开 fd 上这条方向没有权利一律 `EBADF` |
| `t16: 无 File::Write 时 write` | `-EACCES(-13)` | `-EBADF(-9)` | 同上 |
| `b3: enforce: 0 权利后 lseek` / `fstat` | `-EACCES(-13)` | **不变** | `lseek`/`fstat` 没有 POSIX 对应物，仍按能力层默认 `EACCES` |
| `b3: 子目录里的文件先撞权利` / `没有该目录的 Create` | `-EACCES(-13)` | **不变** | 那是 `openat` 阶段的拒绝，POSIX 就是 `EACCES` |

**另有一条判据需要改内容而不只是改期望**：`b3: cap: 收窄后 write` 原来开的是只读 fd，
本 ADR 之后"不收窄也写不了"，它会退化成**空判据**；已改为在覆盖层新建可写 fd，
并补「收窄前 `write == 1`」的正对照。
