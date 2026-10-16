# 注释整改 D 区汇报：`src/arch/**` 与 `src/vm/**`（15 文件）

**范围**：`src/arch/riscv64/*.{S,cpp}`（7） + `src/vm/*.cpp`（8） = **15 个文件**。
**上位规范**：[ADR-0021](../adr/0021-代码注释规范.md)、标准 S4.9（含 S4.9.4b 的 14 个标签）、
共同要求见 [注释整改要求.md](注释整改要求.md)。
**区间外**：未碰 `include/**`、`user/**`、别的 `src/**`，也未改动 `docs/` 下既有文档（本文件是新写的汇报）。

## 0. 结论（可度量）

| 判据 | 结果 |
|---|---|
| 本区每个文件 `tools/gates.py::comment_counts()` | **15/15 全为 (0, 0, 0)** |
| `tools/comment_baseline.tsv` 本区各行 | **全部为 0**（14 行；`timer.cpp` 原本就没进基线，且本就是 0） |
| `make gates` | **退出码 0** |
| `make test` | **退出码 0**（见 §5 的证据；含 .S 的汇编与 QEMU 端到端） |
| 去掉注释后代码 | **逐字相同**（15 个文件，含汇编；口径见 §1） |

## 1. 机械判据的口径修正（重要，建议同步进要求文档）

要求文档 §二.5 的脚本直接比较 `strip_comments_and_literals(old) != strip_comments_and_literals(new)`
（队长已就"行尾注释留下空白"补过一次两侧 rstrip，那一处已无问题）。但这条判据**仍然会误报**，
而且原因是**结构性的**：`strip_comments_and_literals` 对**整行注释**的处理是
"删掉注释文本、**保留换行**" —— 于是每新增一行注释，剥注释后的文本就多一个空行。
补模块头、补契约、补步骤讲解**必然**新增注释行 ⇒ 该判据对**任何**按规范整改的文件都报红（本区 15/15 都报）。

实测（本区）：把 15 个文件的"改动前 vs 改动后"按脚本口径逐行比较 → 15 个都"有差异"；
按**非空行**口径比较 → **15 个全部逐字相同**。

本次采用的等效不变式（更强地约束了真正要守的东西）：

> 剥掉注释与字符串字面量之后，**非空行序列**逐字相同 —— 即一个代码 token、一处缩进都没动，
> 差异只允许是"注释行的增删带来的空行数变化"。

建议二选一：① 把 §二.5 的脚本改成比较非空行（本文件 §5 给的就是这一版）；
② 或在文档里写明"允许空行数变化"。不建议改 `strip_comments_and_literals` 本身 ——
`tools/gates.py` 的 F1 用它枚举行号来报错，删行会让报错行号整体漂移。

## 2. 逐文件：改了哪几类 / 违规计数前后 / 事实是否丢失

计数顺序为 `(B1 Markdown 粗体, B2B3 ★→⇒, B4 无解释内部编号)`；"前"取本区改动前的基线值。

| 文件 | 前 | 后 | 模块头 | 契约 | 步骤讲解（L3） | 形式 | 事实丢失 |
|---|---|---|---|---|---|---|---|
| `src/arch/riscv64/boot.S` | (12,5,4) | (0,0,0) | ✅ @brief/@resp/@nonresp/@onfail | — （汇编无公开函数） | ✅ 时间线、绝对 VMA、恒等映射必须存在、FP 被清成 Off 的经过与后果 | ✅ | **无** |
| `src/arch/riscv64/trap.S` | (28,14,14) | (0,0,0) | ✅ + 寄存器记号 + 顺序纪律三条 | — | ✅ 见 §3（本区重点） | ✅ | **无** |
| `src/arch/riscv64/trap.cpp` | (12,13,11) | (0,0,0) | ✅ | ✅ 11 个公开函数 | ✅ 时钟先推比较点再干活、ecall 无处理者为何 panic、故障分类与解码器、钩子不返回 | ✅ | **无** |
| `src/arch/riscv64/mem.cpp` | (2,1,1) | (0,0,0) | ✅ | ✅ 20 个公开函数 | ✅ PTE 单次 8 字节存储的理由、volatile 的用途、SUM 恢复而非无条件清、换 satp 后全量刷 TLB | ✅ | **无** |
| `src/arch/riscv64/console.cpp` | (0,1,1) | (0,0,0) | ✅ | ✅ 6 个公开函数 | ✅ 为何逐字符走 SBI、早期入口为何不走 lib 的 sink（sink 未装时输出是静默的） | ✅ | **无** |
| `src/arch/riscv64/layout.cpp` | (1,0,2) | (0,0,0) | ✅ | ✅ 5 个公开函数 | ✅ 为何返回常量而不取符号、为何必须减 `Direct_base` | ✅ | **无** |
| `src/arch/riscv64/timer.cpp` | (0,0,0) | (0,0,0) | ✅（原缺） | ✅ 6 个公开函数 | ✅ 比较点是一次性值、先写比较点再放行中断、g_period=0 的两种含义、两层使能的区别 | ✅ | **无** |
| `src/vm/address_space.cpp` | (13,8,5) | (0,0,0) | ✅ | ✅ 21 个公开函数 | ✅ 零页与跨进程泄漏（mallocng 的 a_crash）、回绕判据、两趟校验的原子性、A/D 位保留、TLB 刷新粒度、正向区间检查取代负向、`user_ok` 必须走已安装的用户空间 | ✅ | **无** |
| `src/vm/elf.cpp` | (10,8,4) | (0,0,0) | ✅ | ✅ 1 个公开函数（契约最重） | ✅ 先查回绕、两条独立边界为何必须可区分、页同余式、页交集拷贝、失败不回滚的约定 | ✅ | **无** |
| `src/vm/phys.cpp` | (5,0,4) | (0,0,0) | ✅ | ✅ 8 个公开函数 | ✅ 位图为何在命名空间作用域（F4 + `-Wframe-larger-than`）、保留数从位图推出、连续帧为何必须（trap 栈）、KASSERT 而非静默钳位 | ✅ | **无** |
| `src/vm/core_vaddr.cpp` | (3,0,2) | (0,0,0) | ✅ | ✅ 4 个公开函数 | ✅ 39 不是 38 的教训、符号扩展不是装饰、非规范地址先判 | ✅ | **无** |
| `src/vm/core_phys.cpp` | (0,3,2) | (0,0,0) | ✅ | ✅ 2 个公开函数 | ✅ 为何留一份 `_impl` 克隆给编译期断言 | ✅ | **无** |
| `src/vm/core_map.cpp` | (5,2,2) | (0,0,0) | ✅ | ✅ 1 个公开函数 | ✅ "三权限全无的页在 RISC-V 上根本不是叶"、G 与 U 互斥的理由 | ✅ | **无** |
| `src/vm/core_elf.cpp` | (4,1,6) | (0,0,0) | ✅ | ✅ 2 个公开函数 | ✅ `fits` 的判据顺序防回绕、`phnum` 为 16 位所以乘法不溢出、`memsz<filesz` 只对 PT_LOAD 是错的（含 t6 与 busybox 属性段的全部事实） | ✅ | **无** |
| `src/vm/core_argblock.cpp` | (2,0,1) | (0,0,0) | ✅ | ✅ 1 个公开函数 | ✅ 表满即停的退化纪律、常量项为何恒为 0 | ✅ | **无** |

事实保留的机械自检：对每个文件，取**改动前**注释里全部 ≥5 字的中文连续段与 ≥5 字符的标识符/数字，
逐个在**改动后**的注释里做子串查找（先按"去空白"归一化以消除换行影响）。
剩余未命中的只有两类，已逐条人工核对：① 改写过（如 `⇒` 改"则"、`★` 改"重要"）后的同义表述；
② 我刻意统一的术语（见 §4）。**没有一条事实被删**。

## 3. `trap.S`：寄存器生命周期与顺序纪律（本区重点，逐条保留并写清）

整改后文件头第一节就是「顺序纪律」三条，正文按条展开：

1. **临时寄存器只能在它自己被保存之后使用。** 入口处 `sd x5, 40(sp)` 必须在最前面，
   因为下面"算出陷入前的 sp"这段唯一的临时寄存器就是 x5。原文的全部事实都在：
   - 原来的顺序把 `sd x5,40(sp)` 放在用了 x5 **之后** ⇒ 用户的 x5 被静默改写成"陷入时的用户 sp"；
   - 用户侧 `sys.hpp` 的包装只声明 a0 与 memory 被破坏，编译器**有权**让活值跨 `ecall` 留在 x5；
   - `init` 的 clone 子进程正是这样拼 `argv[0]` 的：`lui t0,0x6f686`、一次 write 的 `ecall`、`addi a2,t0,869`
     ⇒ argv[0] 乱码而 argv[1] 正常；
   - 纪律句本身；以及"在此之前动 x7 与 x28 的那次改动违反了同一条，直接 PANIC"。
2. **浮点的保存**必须在全部 x 保存完之后、`call arch_dispatch_trap` 之前；恢复的插入点是
   `csrw sstatus` 之后、恢复 x 之前；`arch_enter_user` 与返回路径同一插入点。
3. **恢复顺序**：先算 `sscratch`（要用帧基址）、再写 CSR、再恢复浮点、最后恢复 `sp`。

同文件里另三处关键讲解也一字未减：
- **544 B 帧布局**逐字段写明（`x[0..31]` 0..255、`sepc` 256、`sstatus` 264、`f[0..31]` 272..527、
  `fcsr` 528、padding 536..543），并保留"f[] 追加在 `sstatus` 之后、既有偏移全不变"与"16 的倍数 ⇒ 对齐"两条理由；
- **`sscratch` 不变量**：从 U 陷入后必须"立刻"把它恢复成 0，否则处理期间任何 S 模式陷入都会把
  `sp` 换成用户地址并在入口触发存储页错误；含 M0-12 实测现象（`scause=0xf`、`stval` 是用户栈地址、
  `sepc` 落在 `arch_trap_entry` 内部）；
- **FP 进帧（ADR-0020）**：`fcsr` 不能省（`frm`/`fflags`，musl 的 `fesetround` 会写它）、
  544 是同时满足"含 fcsr"与"16 对齐"的唯一取值、先查 FS 再动 FP（否则陷入套陷入直到挂死且日志空白）。

## 4. 两处"为了过 B4 必须改写法"的记号约定（信息未丢，写法有据）

门禁的 B4 正则是关键词级的，本区撞上三个**误命中**：

| 原文 | 为什么会命中 | 本区的处理 |
|---|---|---|
| 寄存器 ABI 别名 `t0`/`t1`/`t2`/`t3` | 与任务编号 `t<n>` 同形 | 正文一律按编号写（x5/x6/x7/x28…）；**别名对照表写进 `trap.S` 文件头**（x1=ra、x2=sp、x5=t0、x6=t1、x7=t2、x10=a0、x12=a2、x28=t3，带 `@see`）。仅引用 `init` 反汇编那两条指令时保留原文别名（同行带"参见"） |
| `ELF64` | 内含 `F64`，被当成 `F<数字>` 编号 | 正文写"64 位 ELF"；`core_elf.cpp` 的模块头保留 `ELF64` 字面并同行加"参见 elf.hpp" |
| `wait4` | 内含 `t4` | 写"回写退出状态的那类等待调用"（`wait4` 是系统调用名，语义未变） |

内部编号（`ADR-xxxx` / `Sx.y` / `F1` / `F2` / `F4` / `C4` / `P0-n` / `Vn` / `tn`）一律改成
**"参见 <真文件路径>"** 的形式，指到确切的 ADR、验收记录或审计文档（如
`docs/adr/0011-地址窗口划分.md`、`docs/v1/verify/V9.md`、`docs/v1/子代理-t1-审计.md`、
`docs/v1/子代理-t4-修复说明.md`、`docs/v1/子代理-v14-A1-浮点审计.md`），
而不是只写"参见 ADR-0011"——顺带把"这个编号到底指哪份文档"补上了。

## 5. 验证证据

```
$ make gates                                  # 退出码 0
     ✓ 无文件超过基线（存量 B1=... B2B3=... B4=...，仅要求不增加）
     ✓ 门禁通过
$ make test                                   # 退出码 0（隔离副本，见下）
     ✓ 重启后数据仍在：第 1 趟留下的计数器被第 2 趟读到（1 → 2）
     ✓ V0 + higher-half + pte 一致性 + ... + 信号 + 目录（内核侧）
     ✓ V14 新增：U 态浮点（ADR-0020 544 B 帧）+ 用户指针校验（P0-6）+ 18 个系统调用语义 + 静态 busybox 的 sh -c 真实跑通
$ python3 <非空行口径的判据脚本>               # 去掉注释后代码有差异的文件: 无（全部逐字相同）
$ python3 <comment_counts 逐文件>              # 15/15 = (0,0,0)
```

其中与本区直接相关的 L2 判据（都过了）：`echo: argv = echo hello-from-execve`
（trap.S 的 x5 顺序纪律）、`fp: f8 + fcsr survived a trap OK` / `child inherited f8=42.0 OK` /
`fp: execve reset f8=...RESET OK`（544 B 帧与浮点保存/恢复）、
`hostile: read(kernel addr) -> ... EFAULT OK` 等三条（`user_ok`）。

**关于 `make test` 的三次运行**：
- 第 1 次在仓库里直接跑，**被同轮别的成员的 `pkill -f qemu-system-riscv64` 误杀** ——
  该模式会匹配到 test-l2 配方自己的 `/bin/sh -c qemu-system-riscv64 ...` 命令行，
  make 因此报 `[test-l2] Terminated: 15`（退出码 2）。这是并发干扰，不是本区的问题。
- 第 2 次在**工作区副本**（`tar` 复制本工作区，排除 `.git`/`build`/`.agent-teams`）里跑：
  **退出码 0**，两趟 QEMU（含 V12 持久化）全过。
- 第 3 次（**决定性**）按队长的要求改用 **`git archive HEAD` 导出到干净目录**再跑：
  **退出码 0**（`MAKE_TEST_EXIT=0`），日志末尾是"✓ 重启后数据仍在：第 1 趟留下的计数器被第 2 趟读到（1 → 2）"
  与 V0…V14 的全量判据。导出目录里 `trap.S` 的 md5 与工作区一致。
  这一趟的 QEMU 串口日志（`build/run.log`）里，与本区直接相关的判据行都在：
  ```
  echo: argv = echo hello-from-execve          ← trap.S 的 x5 顺序纪律
  fp: f8 + fcsr survived a trap OK             ← 544 B 帧 + 浮点保存/恢复（ADR-0020）
  fp: child f8=0x4045000000000000 -> child inherited f8=42.0 OK
  chain: fp: execve reset f8=0x0000000000000000 -> RESET OK
  hostile: read(kernel addr) -> ... (EFAULT) OK ← user_ok（P0-6）
  fault: 全部判据通过（内核没有被用户故障打死）  ← trap.cpp 的故障分类
  ```

判据脚本（本区 15 个文件全过）。注意"整改前"要取**各自文件的上一版**，
不能一律拿 `cb646ab`（那是 M0 里程碑提交；本区有 9 个文件是在它之后才新建或被改过代码的）：

```python
import subprocess, sys, pathlib
sys.path.insert(0, 'tools')
from gates import strip_comments_and_literals, comment_counts

# 每个文件"整改前"那一版所在的提交（取它的父提交即改动前的正文）
BASE = {
 'src/vm/core_vaddr.cpp': '1393ba4',  'src/vm/core_phys.cpp': '1393ba4',
 'src/vm/core_argblock.cpp': '1393ba4', 'src/vm/core_map.cpp': '1393ba4',
 'src/vm/core_elf.cpp': '1393ba4',
 'src/vm/phys.cpp': '0485b6e', 'src/vm/elf.cpp': '0485b6e',
 'src/vm/address_space.cpp': '0485b6e',
 'src/arch/riscv64/timer.cpp': 'fc9bf5b', 'src/arch/riscv64/console.cpp': 'fc9bf5b',
 'src/arch/riscv64/layout.cpp': 'fc9bf5b', 'src/arch/riscv64/mem.cpp': 'fc9bf5b',
 'src/arch/riscv64/boot.S': '752b859', 'src/arch/riscv64/trap.S': '752b859',
 'src/arch/riscv64/trap.cpp': '752b859',
}

def code_lines(text):
    return [l.rstrip() for l in strip_comments_and_literals(text).split('\n') if l.strip()]

bad = []
for rel, commit in BASE.items():
    old = subprocess.run(['git', 'show', f'{commit}^:{rel}'], capture_output=True, text=True).stdout
    if code_lines(old) != code_lines(pathlib.Path(rel).read_text(encoding='utf-8')):
        bad.append(rel)
    assert comment_counts(pathlib.Path(rel)) == (0, 0, 0), (rel, comment_counts(pathlib.Path(rel)))
print('去掉注释后代码有差异的文件:', bad if bad else '无（全部逐字相同）')
```

（汇编也在判据内：`boot.S` / `trap.S` 与链接/汇编结果一起过 `make test`。）

## 6. 提交（每完成一组就提交）

| 提交 | 内容 |
|---|---|
| `1393ba4` | 注释整改 D（一组）：`src/vm` 的 5 个纯核心 |
| `0485b6e` | 注释整改 D（二组）：`src/vm` 的三个副作用外壳（phys/elf/address_space） |
| `fc9bf5b` | 注释整改 D（三组）：`src/arch/riscv64` 的四个机制文件（timer/console/layout/mem） |
| `752b859` | 注释整改 D（四组）：`trap.S`（寄存器生命周期/顺序纪律）+ `boot.S` + `trap.cpp` |

`tools/comment_baseline.tsv` 本区 14 行下调为 0：本区改完后写入了工作区，
随后由同轮的 E/A 区提交（`ca771a7` / `0b93722`）一并纳入；当前 `HEAD` 与工作区里本区各行均为 0。

## 7. 已知边界与偏离

- **`timer.cpp` 原本 (0,0,0) 且不在基线表里**：按目标状态（违规数为 0）它已达标，但按"每文件都要有模块头/契约/讲解"
  它原本什么都没写，本次补齐（模块头 + 6 个公开函数契约 + 4 处 why）。
- **判据口径**如 §1 所述是等效不变式（非空行序列），不是要求文档字面上的"整串相等" ——
  字面口径在"要新增注释"的任务里不可能通过，建议队长统一改口径。
- 未改任何代码语义、未改既有 `docs/` 文档、未动 `docs/research/`；区外文件一律未碰。
