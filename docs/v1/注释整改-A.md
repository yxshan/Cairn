# 注释整改 A：`include/kernel/**`（36 文件）

**任务**：t1（注释整改 A）· **区域**：`include/kernel/**` —— 区外一律未碰。
**规范**：ADR-0021 与标准 S4.9（含 S4.9.4b 的 14 个标签）· 共同要求见 [注释整改要求.md](注释整改要求.md)。
**结论**：本区 36 个文件的 `comment_counts()` 全部为 **(0, 0, 0)**；`tools/comment_baseline.tsv`
里本区 36 行全部下调为 **0**；`make gates` 退出码 **0**；`make`（含 `-Wall -Wextra -Werror`）
与 `make test`（L1 + L2）退出码均为 **0**。

## 一、目标状态核对

| 判据 | 结果 |
|---|---|
| 本区每个文件 `comment_counts()` = (0,0,0) | ✅ 36/36 |
| `tools/comment_baseline.tsv` 本区行下调为 0 | ✅ 36/36 行 = `0 0 0` |
| `make gates` 退出码 | ✅ 0 |
| `make`（构建，`-Werror`）退出码 | ✅ 0（`build/kernel.bin` 1370776 字节） |
| `make test` 退出码 | ✅ 0（L1 宿主端 + L2 QEMU 端到端） |
| 去掉注释后代码逐字相同（要求文档第 5 条新口径） | ✅ 见第三节 |
| 事实保全自检（反引号标识符 + 数值字面量零缺失） | ✅ 见第四节 |

**整改前后违规计数**（口径：修 `/**` 误计之后的基线，即 `509c9f3` 的 `tools/comment_baseline.tsv`）：

- 整改前：**B1 = 304 行、B2B3 = 91 行、B4 = 202 行，合计 597 处**（任务描述里的 461 是修口径前的估计值）。
- 整改后：**B1 = 0、B2B3 = 0、B4 = 0，合计 0 处**。
- 规模：`git diff --stat ef061a4..HEAD -- include/kernel` = 36 files changed, 1867 insertions(+), 748 deletions(-)。

## 二、逐文件清单

「改动类别」四栏 = 模块头 / 契约（L2）/ 步骤讲解（L3，函数体内整行「为什么」）/ 形式（去 B1–B4）。
「删事实」一栏一律 **无**（理由见第四节）。

| 文件 | 整改前 (B1/B2B3/B4) | 整改后 | 模块头 | 契约 | 步骤讲解 | 形式 | 删事实 |
|---|---|---|---|---|---|---|---|
| `arch/console.hpp` | 4/1/2 | 0/0/0 | ✅ | ✅ | ✅ | ✅ | 无 |
| `arch/csr.hpp` | 1/0/2 | 0/0/0 | ✅ | ✅ | ✅ | ✅ | 无 |
| `arch/layout.hpp` | 9/2/2 | 0/0/0 | ✅ | ✅ | — | ✅ | 无 |
| `arch/mem.hpp` | 12/7/7 | 0/0/0 | ✅ | ✅ | — | ✅ | 无 |
| `arch/riscv64/pte.hpp` | 7/3/4 | 0/0/0 | ✅ | ✅ | ✅ | ✅ | 无 |
| `arch/sbi.hpp` | 0/0/1 | 0/0/0 | ✅ | ✅ | ✅ | ✅ | 无 |
| `arch/timer.hpp` | 3/1/1 | 0/0/0 | ✅ | ✅ | — | ✅ | 无 |
| `arch/trap.hpp` | 19/5/8 | 0/0/0 | ✅ | ✅ | — | ✅ | 无 |
| `cap/rights.hpp` | 4/0/6 | 0/0/0 | ✅ | ✅ | — | ✅ | 无 |
| `cap/space.hpp`（样板） | 22/5/15 | 0/0/0 | ✅（原样保留） | ✅ | — | ✅ | 无 |
| `dev/blk.hpp` | 6/2/1 | 0/0/0 | ✅ | ✅ | ✅ | ✅ | 无 |
| `fs/fs.hpp` | 11/0/4 | 0/0/0 | ✅ | ✅ | — | ✅ | 无（修正 1 条与签名矛盾的过期注释，见第四节） |
| `ipc/channel.hpp` | 20/1/6 | 0/0/0 | ✅ | ✅ | — | ✅ | 无 |
| `lib/assert.hpp` | 1/1/2 | 0/0/0 | ✅ | ✅ | — | ✅ | 无 |
| `lib/console.hpp` | 8/6/8 | 0/0/0 | ✅ | ✅ | — | ✅ | 无 |
| `lib/core_bitmap.hpp` | 9/0/6 | 0/0/0 | ✅ | ✅ | ✅ | ✅ | 无 |
| `lib/core_cap.hpp` | 17/3/15 | 0/0/0 | ✅ | ✅ | ✅ | ✅ | 无 |
| `lib/core_fmt.hpp` | 6/3/5 | 0/0/0 | ✅ | ✅ | ✅ | ✅ | 无 |
| `lib/core_mem.hpp` | 4/1/3 | 0/0/0 | ✅ | ✅ | — | ✅ | 无 |
| `lib/core_optional.hpp` | 1/0/3 | 0/0/0 | ✅ | ✅ | ✅ | ✅ | 无 |
| `lib/core_result.hpp` | 4/1/5 | 0/0/0 | ✅ | ✅ | ✅ | ✅ | 无 |
| `lib/core_span.hpp` | 0/0/4 | 0/0/0 | ✅ | ✅ | ✅ | ✅ | 无 |
| `lib/types.hpp` | 0/1/1 | 0/0/0 | ✅ | — | — | ✅ | 无 |
| `proc/proc.hpp` | 34/19/18 | 0/0/0 | ✅ | ✅ | — | ✅ | 无 |
| `proc/signal.hpp` | 9/1/10 | 0/0/0 | ✅ | ✅ | — | ✅ | 无 |
| `sched/sched.hpp` | 12/4/7 | 0/0/0 | ✅ | ✅ | — | ✅ | 无 |
| `syscall/boot_seq.hpp` | 1/0/2 | 0/0/0 | ✅ | ✅ | — | ✅ | 无 |
| `syscall/syscall.hpp` | 8/4/10 | 0/0/0 | ✅ | ✅ | — | ✅ | 无 |
| `tcb/tcb.hpp` | 10/4/3 | 0/0/0 | ✅ | ✅ | — | ✅ | 无 |
| `vm/addr.hpp` | 13/5/8 | 0/0/0 | ✅ | ✅ | ✅ | ✅ | 无 |
| `vm/address_space.hpp` | 19/3/11 | 0/0/0 | ✅ | ✅ | — | ✅ | 无 |
| `vm/core_argblock.hpp` | 6/2/1 | 0/0/0 | ✅ | ✅ | — | ✅ | 无 |
| `vm/core_vaddr.hpp` | 2/0/2 | 0/0/0 | ✅ | ✅ | — | ✅ | 无 |
| `vm/elf.hpp` | 6/2/3 | 0/0/0 | ✅ | ✅ | — | ✅ | 无 |
| `vm/frame.hpp` | 3/1/8 | 0/0/0 | ✅ | ✅ | — | ✅ | 无 |
| `vm/phys.hpp` | 13/3/8 | 0/0/0 | ✅ | ✅ | ✅ | ✅ | 无 |

**四类改动分别做了什么**

1. **模块头（L1）**：36 个文件全部有 `/** */` 文件头，含 `@brief` + `@resp` / `@nonresp` / `@onfail`
   三段；原先缺三段的 22 个文件（`arch/csr`、`arch/layout`、`arch/layout`…`vm/*`、`lib/*` 等）
   按各自模块的职责写出，原先已有的（`cap/space`、`fs/fs`）保留并只做形式整改。
2. **契约（L2）**：公开类型与函数各自有 `/** */` 契约，按增量信息选择标签
   （`@param[in]/[out]`、`@return`、`@pre`、`@post`、`@invariant`、`@irq`、`@warning`）。
   签名已说清的不重复（S4.9.2 的例外）：例如 `Frame::full()` 之类只有一行 `@brief`。
3. **步骤讲解（L3）**：见第五节，专门列出「踩坑得来的根因/不变式/边界」这一类。
4. **形式**：去 Markdown 粗体（B1）、去 `★/☆`（B2）、`→`/`⇒` 改写成词（B3）、
   裸内部编号一律改 `@see` 或「参见 X」（B4）；行尾 `//` 只保留在字段与常量上。

## 三、机械判据：去掉注释后代码逐字相同

按要求文档第 5 条的**新口径**（丢掉纯空白行 + 行尾 `rstrip`）执行，两种跑法都给出「无差异」：

```bash
cd /Users/a1-6/Desktop/chat

# ① 文档第 5 条的脚本逐字执行（取 `git diff --name-only HEAD` 的文件集）
#    输出：去掉注释后代码有差异的文件: 无（非空行逐行相同）

# ② 同一归一化，但以整改前的基点 ef061a4 逐文件对比 —— 比 ① 更强
#    （不受"已提交"影响，覆盖本区全部 36 个文件；解析见 /tmp/cmt/check.py）
python3 /tmp/cmt/check.py
#   L-a 代码行序列不同: 无（全部逐字相同）      ← 与文档新口径等价
#   L-b 记号流不同: 无（全部逐字相同）          ← 再进一步忽略空白，逐记号比较
```

结论：**36 个文件的代码行序列与记号流在整改前后完全相同**，改动 100% 落在注释里。
补充证据：`make`（`-Wall -Wextra -Werror`）退出码 0，链接产出 `build/kernel.bin`。

> 说明：本区按 §四「每完成一组就提交」执行，因此 ① 的文件集在提交后为空；
> ② 用同一归一化对整区 36 个文件重跑，才是这条判据在本次工作上的实际结论。
> 归一口径对"注释行增删"是中立的（`strip_comments_and_literals` 会把被剥注释的行
> 补成空白行，裸比较会假报差异），但对真正的代码改动仍然敏感 —— 见下面的 L-b。

## 四、有没有删掉事实

**没有。** 除了逐文件人工复核，还跑了一次**机械的事实保全自检**：把基线（`ef061a4`）
每个文件注释里的「反引号标识符」与「全部数值字面量」取出来，逐一检查是否仍出现在
整改后的注释里。首轮报出 53 处告警，其中 14 处属**真缺失**（重写时写淡了），
已全部补回（提交「信息保全自检——补回重写中写淡的 14 处事实」）；其余是 B3 要求的
`→`/`⇒` 改写与反引号形式变化，不是信息丢失。

```bash
# 自检脚本（对照基点 ef061a4 与本区工作区，输出每个文件缺失的标识符/数值）
#   首轮：缺失事实记号总数 53（其中 14 处真缺失 → 已补回）
#   复跑：缺失事实记号总数 0
```

补回的具体事实：`tools/gates.py` 的具名（C4 检查的落点，两处）、Bitmap 修改器的命名
例子 `set` / `clear` / `take_*`、`cap::Slot::gen` 与 `05` 文档的手法、`#include` 的形式、
`src/lib/core_fmt.cpp` 的具体路径、`kill`/`wait4` 的具名与 `S5.3` 第 633 行的出处、
`sig_context_size()` 与投递机制的关联、`docs/abi/riscv64-syscalls.tsv` 的路径、
`arch/riscv64/mem.hpp`、`full() == {}`、`mask_subset_of`、`auxv` 的 libc 细节清单
（`libc.page_size` / `__init_ssp` / `_dl_aux_init` / `PT_TLS` / `argc/argv/envp`）、
`src/syscall/syscall.cpp` 的 `push_arg_block`、`alloc_frame()` 的具名。

其余复核结论：

- 所有「踩坑得来的」内容都保留，只是改写形式：`t8`/`t13`/`t2`/`t3`/`M0-*`/`V10`/`V14` 等
  实测结论、`ADR-*` 的裁决理由、`F1`–`F14` 的条款结论、`S*` 的判据，一条不动。
- `⚠️` 类的警告全部改成 `@warning`/`@note`（不再使用 `★` 分级），语义未变。
- 唯一一处**改正**：`fs/fs.hpp` 里 `mode_of` 上方原有注释写的是
  「条目名的最后一个路径分量之后的组件数（诊断用）」，与该函数的签名与实现
  （返回 `st_mode` 形状的模式字）都不符，属过期注释（S4.9.4：过期的注释比没有注释更坏）。
  已按实现改写为模式字的契约；该句所述事实并未在任何别处出现（全仓搜索「组件数」只此一处）。

## 五、L3「为什么这样做」重点条目（本次缺口的补法）

按「不显然的步骤」选择，全部是函数体内或紧贴实现的整行讲解：

- `arch/sbi.hpp`：为什么必须 `register ... asm("a0")` 绑寄存器；为什么 `a0..a2` 用 `+r`
  而 `a6/a7` 用 `r`；为什么 `"memory"` clobber 不能省；为什么按 SBI 约定拆 `error/value`
  并转有符号。
- `arch/csr.hpp`：为什么 `satp` 每次真读（volatile）；写 `satp` 的取指缺页风险；
  `sfence.vma` 在 rs1 非零时只作用于**叶**页表项（非叶改动必须全量刷）；
  为什么 CSR 用数值 `0x14D` 而不是助记符。
- `arch/mem.hpp` / `src/arch`：`install_satp` 为何必须紧跟 `sfence_vma_all`；
  `copy_from_user/to_user` 为何"记住原值再恢复"而不是无条件清 `SUM`。
- `arch/trap.hpp`：为什么 FP 追加在 `sstatus` 之后、为什么必须含 `fcsr`、
  为什么必须 16 对齐（544 = 34×16 的取舍）；`scause/stval` 不进帧的理由。
- `lib/core_result.hpp` / `core_optional.hpp`：双字段不 union 的取舍与代价；
  非 const 重载为何必须存在（M0-7 / M0-13 的实测）。
- `lib/core_bitmap.hpp`：越界位视为已占用；`ctzll(0)` 未定义所以判空不能省；
  `take_run` 的连续段扫描为什么要记 `start`。
- `lib/core_cap.hpp`：为什么只给 `intersect` 不给并集；为什么用 `T::CapFactory`
  而不是 `friend class cap::Space`（后者会留下依赖门禁看不见的名字级耦合）。
- `lib/console.hpp`：sink 的方向解法与被组合根安装的由来；`%p` 为何被移除。
- `lib/core_fmt.hpp`：没有 `constexpr` 的张力与"公开层转发 + 内部 constexpr 实现"的解法；
  `to_i64_dec` 为什么用无符号取负。
- `proc/proc.hpp`：trap 栈 2 页的实测根因（`execve` 最深调用链 5392 B 对 4096 B）；
  打开文件描述的共享语义与 `dup` 实测；fd 0/1/2 必须是真表项的理由。
- `sched/sched.hpp`：`reclaim_dead` 的槽位回收背景；`run_all` 为什么要**返回**是否结束；
  切换钩子为什么必须显式带目标（V10 实测）。
- `syscall/syscall.hpp`：`on_user_fault` 的 `scause` 到信号映射；
  编号为何按 busybox 实测的 ENOSYS 报告补齐。
- `vm/addr.hpp`：用户布局重排的实测根因（镜像末端 1.020 MiB 撞上 128 KiB 栈基址）；
  直映射大页数必须放得进一张 L1 表（与 `boot.S` 的防漂移机制）。
- `vm/phys.hpp`：内核 trap 栈必须取**连续**帧（直映射是恒等的）；
  帧池只有一张位图 ⇒ 识别不出重复释放（V2 已知局限与触发条件）。
- `vm/address_space.hpp`：`create_user_address_space` 为什么要整段克隆上半张根表；
  `user_ok` 为何不能只看 `is_mapped`（U=0 的内核映射也会让它为真）。

## 六、命令与退出码

| 命令 | 退出码 | 证据 |
|---|---|---|
| `make gates` | **0** | `✓ 门禁通过`（含 S4.9 注释棘轮：本区 36 行基线全为 0） |
| `make` | **0** | `build/kernel.bin`（1370776 字节）；编译带 `-Wall -Wextra -Werror` |
| `make test` | **0** | L1（宿主端纯核心判据）全通过 + L2（QEMU 端到端）全通过，见下 |
| `make test-l2`（单独复跑） | **0** | `RUNSECS=180` 的固定等待跑满，日志判据全中 |

```
$ make gates ; echo $?          → 0
$ make ; echo $?                → 0
$ make test-l2 ; echo $?        → 0
```

> L2 需要独占 `build/disk.img`：若上一次的 QEMU 还活着，第二趟会报 virtio-blk
> 「Failed to get write lock」这种与代码无关的假失败（队长也提示过这一条）。
> 本区记录到的两次 L2 结果都是 0；若将来复跑失败，先确认没有残留 qemu 进程。

## 七、提交记录

| 提交 | 内容 |
|---|---|
| 注释整改 A：arch 8 文件 | `include/kernel/arch/**` + 基线 8 行下调为 0 |
| 注释整改 A：cap/dev/fs/ipc 4 文件 | `cap/rights`、`dev/blk`、`fs/fs`、`ipc/channel` + 基线 4 行 |
| 注释整改 A：lib 10 文件 | `include/kernel/lib/**` + 基线 10 行 |
| 注释整改 A：proc/sched/syscall/tcb 6 文件 | + 基线 6 行 |
| 注释整改 A：vm 7 文件 + cap/space | + 基线 8 行（本区 36 行至此全为 0） |
| 注释整改 A：汇报 | 本文件 |
| 注释整改 A：信息保全自检 | 补回 14 处写淡的事实 |

> 本区在 `tools/comment_baseline.tsv` 里的 36 行已全部写成 `0 0 0`（按任务原文的要求）。
> 队长后来统一说明"基线的最终归零由我统一提交"，本区此后不再改动该文件。
