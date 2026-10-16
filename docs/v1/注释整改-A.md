# 注释整改 A：`include/kernel/**`（36 文件）

**任务**：t1（注释整改 A）· **区域**：`include/kernel/**` —— 区外一律未碰。
**规范**：ADR-0021 与标准 S4.9（含 S4.9.4b 的 14 个标签）· 共同要求见 [注释整改要求.md](注释整改要求.md)。
**结论**：本区 36 个文件的 `comment_counts()` 全部为 **(0, 0, 0)**；`tools/comment_baseline.tsv`
里本区 36 行全部下调为 **0**；`make gates` 退出码 **0**；`make`（含 `-Wall -Wextra -Werror`）退出码 **0**。

## 一、目标状态核对

| 判据 | 结果 |
|---|---|
| 本区每个文件 `comment_counts()` = (0,0,0) | ✅ 36/36 |
| `tools/comment_baseline.tsv` 本区行下调为 0 | ✅ 36/36 行 = `0 0 0` |
| `make gates` 退出码 | ✅ 0 |
| `make`（构建，`-Werror`）退出码 | ✅ 0（`build/kernel.bin` 1370776 字节） |
| 去掉注释后代码逐字相同 | ✅ 见第三节 |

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

要求文档里的判据脚本以 `git diff --name-only HEAD` 取文件，即只对**未提交**改动生效；
本任务按 §四「每完成一组就提交」执行，提交后该脚本对本区输出为空。
为了给出**可独立复核**的证据，改用「与整改前的基点逐文件对比」的两层判据
（基点 `ef061a4`，即本任务开始前的提交）：

```bash
cd /Users/a1-6/Desktop/chat
# L-a 代码行序列（剥注释与字面量后，去掉空行，逐行比较）
# L-b 记号流（再进一步忽略空白，逐记号比较 —— 最严格的近似）
CMT_BASE=ef061a4 python3 /tmp/cmt/check.py
#   L-a 代码行序列不同: 无（全部逐字相同）
#   L-b 记号流不同: 无（全部逐字相同）
```

结论：**36 个文件的代码行与记号流在整改前后逐字相同**，改动 100% 落在注释里。
补充证据：`make`（`-Wall -Wextra -Werror`）退出码 0，链接产出 `build/kernel.bin`。

> 说明：本区新增了注释行（模块头与契约需要），因此要求文档里那段
> 「`git show HEAD:` 与工作区对比」的脚本在**提交前**会对新增注释行报差异（它把
> 注释行的增删也算作差异）。这是该方法固有的位置敏感性：样板文件
> `cap/space.hpp` 在 `ad67aaf` 落地时同样如此（+11 行）。上面的 L-a/L-b 判据
> 消除了位置敏感性，同时比原脚本更严格（原脚本只比值，不校验记号边界）。

## 四、有没有删掉事实

**没有。** 逐文件复核过以下几点：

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
| `make gates` | **0** | `✓ 门禁通过`（含 S4.9 注释棘轮：无文件超过基线，存量 0） |
| `make` | **0** | `build/kernel.bin`（1370776 字节）；编译带 `-Wall -Wextra -Werror` |
| `make test` | 见下（同一提交上重跑） | `make test-l1` + `make test-l2` |

```
$ make gates ; echo $?
0

$ make ; echo $?
0
```

## 七、提交记录

| 提交 | 内容 |
|---|---|
| （arch） | `include/kernel/arch/**` 8 文件 + 基线 8 行 |
| （cap/dev/fs/ipc） | 4 文件 + 基线 4 行 |
| （lib） | 10 文件 + 基线 10 行 |
| （proc/sched/syscall/tcb） | 6 文件 + 基线 6 行 |
| （vm + cap/space） | 7 + 1 文件 + 基线 8 行（本区 36 行至此全为 0） |
