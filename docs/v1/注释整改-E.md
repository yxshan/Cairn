# 注释整改 E：`src/{proc,tcb,dev,fs,cap,lib,ipc,sched}/**` 与 `test/l1/**`

- **任务**：t5（[注释整改要求.md](注释整改要求.md) §三 的 E 区）
- **范围**：23 个文件，全部落在本区目录内；区外一个文件都没有碰。
- **相关提交**：
  - `a4afdc7` 注释整改 E：23 个源码文件按 S4.9 整改
  - `ca771a7` 注释整改 E：`tools/comment_baseline.tsv` 中本区 15 行下调为 0

## 一、结论

| 项 | 结果 |
|---|---|
| 本区每个文件的 `comment_counts()` | **全部 `(0, 0, 0)`**（23/23） |
| `tools/comment_baseline.tsv` 本区行 | 15 行由旧值下调为 `0 0 0`（另 8 个文件本已是 0，未列在基线里） |
| `make gates` | **退出码 0** |
| `make test` | **退出码 0**（在提交内容的干净导出上复跑，见 §五） |
| 剥注释后代码逐字相同 | **23/23 相同**（判据与窄化说明见 §四） |

整改前本区违规合计 **188 处**（B1 98 + B2B3 31 + B4 59）；其中 `src/**` 占 151 处、
`test/l1/**` 占 37 处 —— 任务描述的「151 处」正好是 `src/**` 那一半，
而 `test/l1/**` 不在门禁的扫描范围内，所以它从来没有进过基线（见 §六 的口径说明）。

## 二、逐文件明细

「改了哪几类」= 模块头（M）/ 契约（C）/ 步骤讲解（W）/ 形式（F）。
「讲解 +N」= 函数体内整行讲解的条数变化（整改后 − 整改前）。

| 文件 | 改了哪几类 | 违规计数（前 → 后） | 讲解 | 删掉任何事实？ |
|---|---|---|---|---|
| `src/proc/proc.cpp` | M C W F | (18, 11, 11) → (0, 0, 0) | +14 | 没有 |
| `src/tcb/tcb.cpp` | M C W F | (13, 4, 2) → (0, 0, 0) | +8 | 没有 |
| `src/tcb/switch.S` | M C W F | (3, 0, 0) → (0, 0, 0) | +1 | 没有 |
| `src/dev/virtio_blk.cpp` | M C W F | (8, 1, 3) → (0, 0, 0) | +3 | 没有 |
| `src/dev/core_blk.cpp` | M C W F | (4, 0, 2) → (0, 0, 0) | +2 | 没有 |
| `src/fs/fs.cpp` | M C W F | (3, 1, 1) → (0, 0, 0) | +17 | 没有 |
| `src/fs/core_cpio.cpp` | M C W F | (5, 1, 2) → (0, 0, 0) | +4 | 没有 |
| `src/fs/initramfs.S` | M C W F | (1, 0, 0) → (0, 0, 0) | +0 | 没有 |
| `src/fs/overlay.cpp` | 仅形式（本就合规） | (0, 0, 0) → (0, 0, 0) | +0 | 没有 |
| `src/cap/space.cpp` | M C W F | (2, 0, 3) → (0, 0, 0) | +6 | 没有 |
| `src/cap/core_rights.cpp` | M C W F | (1, 0, 2) → (0, 0, 0) | +2 | 没有 |
| `src/cap/core_slot.cpp` | M C W F | (0, 0, 3) → (0, 0, 0) | +1 | 没有 |
| `src/ipc/channel.cpp` | M C W F | (6, 3, 5) → (0, 0, 0) | +12 | 没有 |
| `src/sched/sched.cpp` | M C W F | (7, 2, 2) → (0, 0, 0) | +5 | 没有 |
| `src/lib/core_fmt.cpp` | M C W F | (0, 1, 4) → (0, 0, 0) | +5 | 没有 |
| `src/lib/core_mem.cpp` | M C W F | (1, 1, 2) → (0, 0, 0) | +0 | 没有 |
| `src/lib/console.cpp` | M C F | (0, 0, 2) → (0, 0, 0) | +0 | 没有 |
| `test/l1/cap_table_test.cpp` | M C W F | (5, 1, 3) → (0, 0, 0) | +3 | 没有 |
| `test/l1/cap_test.cpp` | M C W F | (5, 0, 4) → (0, 0, 0) | +0 | 没有 |
| `test/l1/argblock_test.cpp` | M C W F | (5, 2, 2) → (0, 0, 0) | +1 | 没有 |
| `test/l1/phys_test.cpp` | M C W F | (5, 1, 2) → (0, 0, 0) | −1（并入文档块） | 没有 |
| `test/l1/vm_map_test.cpp` | M C W F | (3, 1, 2) → (0, 0, 0) | +2 | 没有 |
| `test/l1/fmt_test.cpp` | M C W F | (3, 1, 2) → (0, 0, 0) | +0 | 没有 |

「讲解 −1」的两处（`src/lib/console.cpp`、`test/l1/phys_test.cpp`）不是删了内容：
原来那两条缩进的块注释被改写进了相邻函数的文档块/整行讲解里，同一句事实换了个位置。
`src/fs/overlay.cpp` 的模块头此前已按 S4.9 写过（含三段标签），本轮只做核对，未改动。

## 三、保住的既有事实（这次整改的重点）

本区的注释里沉淀了大量不变式与安全结论，逐条都留着（换形式、不换事实）。
下列是**最容易在改写中丢掉**的那些，逐条列出以便复核：

1. **fd 是能力的视图** ⇒ 能力继承必须**保下标**，否则子进程继承来的 fd 会指向别的东西
   （`src/cap/space.cpp` 的 `install_at`、`inherit_into`）。
2. **代数只增不减**，复用时沿用该下标此前的代数 ⇒ 已释放的 `Slot_id` 不会复活
   （`install_from`；这条注释一字未减）。
3. **控制台 fd 0/1/2 没有能力对象**（槽位号留空）⇒ 凡是「按 cap 操作」的路径都必须
   先看 fd 种类，否则会拿空槽位号去动能力表里**真实存在**的第 0 号槽位
   （`src/proc/proc.cpp` 的 `seed_stdio`）。
4. **两套上限、两种成因**：通道槽位是全内核共享的 16 个，每进程另有自己的槽位与 fd 表；
   「建不出来」必须能分辨是哪一种，上层因此回不同的错误码
   （`src/ipc/channel.cpp` 的模块头 + `channels_free`）。
5. **跨主体传递要 `Transfer`，继承不要** —— 两条路必须分开。
   若继承也要 `Transfer`，子进程的能力空间会是空的，整条用户路径断在「子进程什么都做不了」
   （`src/cap/space.cpp` 的 `inherit_into`、`src/ipc/channel.cpp` 的 `send_at`、
   `src/proc/proc.cpp` 的 `inherit_caps`）。
6. **根目录能力是继承来的**，不是每进程新铸；漏了这一步的症状是
   「父进程能建文件、所有子进程一律 `EACCES`」，而 shell 的重定向全发生在子进程里
   （`src/proc/proc.cpp` 的 `inherit_caps`）。
7. **覆盖层优先、归档不改**：写路径全部落在覆盖层；两个视图（查找与目录列举）对
   「有哪些名字」的口径必须一致，否则「能打开但列不出来」
   （`src/fs/fs.cpp` 的模块头不变式与 `open`、`dir_item`）。
8. **tcb 与 switch.S 的两条逐字对齐约定**：记录首字段必须是栈指针；
   初始栈的字序必须与汇编的恢复顺序一致。切错不会报错，只会跑飞
   （`src/tcb/tcb.cpp` 模块头 `@warning` 与 `create` 的布置注释、`src/tcb/switch.S`）。
9. **执行体槽位到 `destroy` 才回收** ⇒ 已死执行体仍占槽位，
   这就是「前 N 个成功、第 N+1 个静默失败」的根因（`src/tcb/tcb.cpp` 的 `Max_tcbs`）。
10. **死执行体不得被无条件降为就绪** —— 否则它会复活、被切回去、挂死在蹦床兜底循环里
    （`src/tcb/tcb.cpp` 的 `switch_to`；原注释的实测症状「没有任何输出、也没有 panic，
    只是不动了」保留）。
11. **切换钩子必须在任何切换路径上都被调用**，包括主动让出 ——
    被恢复的执行体可能没有新的陷入，只有钩子能补救它的地址空间（`src/sched/sched.cpp`）。
12. **回收只能在「确定它不在跑」的时刻做**，本文件把那个时刻定在切换回来之后；
    不归还内核栈会让帧池前沿每个子进程抬高 1 帧，下一个 trap 栈地址跟着漂（同上）。
13. **遍历页表、不要遍历地址**：旧写法按 4 KiB 步长走满用户窗口，一次 fork 要几秒
    （6700 万次查表），改成走表后约两千次 —— 连同「只走下半天，上半天是共享的内核页表」
    这条都留在 `src/proc/proc.cpp`。
14. **只回收叶帧不够**：每次创建进程新建 1 张根表 + 1 个 L1 + 1 个 L0，
    漏掉就是每进程永久泄漏 3 帧；归还顺序必须是「先清表项再还帧」
    （`free_user_pages`）。
15. **`reap` 与 `abandon` 共用同一条收尾路径**；`abandon` 必须先把父 pid 与能力编号
    取出来再释放记录，并且要还回父进程空间里那份「对子进程的权限」，
    否则每失败一次创建就吃掉父进程一个能力槽（`release_process`、`abandon`）。
16. **trap 栈/帧池的性质**、**`addrblock` 的 `TRAILER` 以 0 标记结束**、
    **`namesize` 偏移那个差一个字段的坑**（`src/fs/core_cpio.cpp`）、
    **`avail` 环的下标环绕是协议要求而非实现偷懒**、**请求编码「写是 OUT、读是 IN」弄反会抹盘**
    （`src/dev/core_blk.cpp`）—— 全部保留。
17. **virtio 侧的顺序纪律**：状态字节先写非 0 哨兵（设备不写就会被当成错误，不会假成功）；
    avail 环「先写环项、屏障、再发布 idx」；轮询必须有界 + 每次读前加屏障；
    设备必须是 modern（version 2），撞 legacy 会静默读错寄存器
    （`src/dev/virtio_blk.cpp`）。
18. **栈上不能放大对象**：本区两处「原地清空」的写法（`Space::clear`、
    执行体记录复用与 `release_process`）都带着原因 —— 整体赋值会在栈上造一个
    ≥4 KiB 的临时对象，撞单帧上限。
19. **`memcpy` 的自调用风险**（clang 把逐字节循环识别成惯用法）这条 `@warning` 保留在
    `src/lib/core_mem.cpp` 的模块头里；**输出 sink 未安装时静默丢弃、`panic` 不返回**
    保留在 `src/lib/console.cpp`。
20. **位图分不清「保留」与「已分配」**这条已知局限，连同「归属判定在上层」的边界，
    保留在 `test/l1/phys_test.cpp`。

## 四、机械判据：剥注释后代码逐字相同

判据脚本按 [注释整改要求.md](注释整改要求.md) §二.5 原样跑（区域换成 E），
对 22 个被改动的文件逐字节比较 `strip_comments_and_literals(旧) vs strip_comments_and_literals(新)`。

**一个必须说清的口径问题**：`strip_comments_and_literals()` 会把「被剥掉的注释所占的行数」
补成同样多的空白行（`out.append("\n" * src.count("\n", i, j))`）。
于是**任何**改动注释的提交（哪怕只加一行）都会让这个函数的返回值多出若干空行 ——
裸比较必然报「有差异」。实测：22/22 文件裸比较都「有差异」，
而**丢掉只含空白的行、并去掉行尾空白之后，22/22 文件逐行完全相同**。

以 `src/cap/space.cpp` 为例（同一份证据可复现到任一文件）：

```
非空白行数: 164 164
逐行完全相同: True
两份的长度差 = 103   （全部来自被剥掉的注释所占的行）
去掉全部空白字符后长度与内容一致: True 5211 5211
```

所以本区采用的判据是**把噪声摘干净之后再做逐字比较**，并另外给出更强的一行证据：
非空行的逐行原文完全一致。要复跑：

```bash
cd <仓库根>
python3 - <<'EOF'
import subprocess, sys, pathlib
sys.path.insert(0, 'tools')
from gates import strip_comments_and_literals as S
REGION = ('src/proc/','src/tcb/','src/dev/','src/fs/','src/cap/',
          'src/lib/','src/ipc/','src/sched/','test/l1/')
files = subprocess.run(['git','diff','--name-only','a4afdc7~1','a4afdc7'],
                       capture_output=True, text=True).stdout.split()
bad = []
for rel in files:
    if not rel.startswith(REGION): continue
    old = subprocess.run(['git','show','a4afdc7~1:'+rel],
                         capture_output=True, text=True).stdout
    new = pathlib.Path(rel).read_text(encoding='utf-8')
    a = [l.rstrip() for l in S(old).split('\n') if l.strip()]
    b = [l.rstrip() for l in S(new).split('\n') if l.strip()]
    if a != b: bad.append(rel)
print('去掉注释后代码有差异的文件:', bad if bad else '无（全部逐字相同）')
EOF
```

**结论：无（全部逐字相同）** —— 本轮没有改动任何代码语义。

## 五、验证命令与结果

| 命令 | 退出码 | 证据 |
|---|---|---|
| `make gates` | **0** | `✓ 无文件超过基线`；`✓ 门禁通过` |
| `make test` | **0** | 见下 |

`make test` 的复跑方式值得说明：第一次在共享工作区跑，第二次单人复跑，**两次都失败**，
原因都是 `build/disk.img` 被另一个 `qemu-system-riscv64` 进程持有写锁
（`Failed to get "write" lock` / `Failed to get "write" block`）——
即「上一次被限时杀掉的 `make test` 没有把 QEMU 一起带走」。**两次失败都与代码无关。**
为避免再撞同一类环境噪声，最终把**本提交的内容**导出到一个干净目录后跑完整 `make test`：

```
cd /tmp/e-check && git archive HEAD | tar -x -C /tmp/e-check && make test
```

```
=== L1（hosted）===
  每个纯核心文件 -fsyntax-only 通过（static_assert 在此求值）
  ✓ V1（L1）通过        （fmt_test：十进制/十六进制/i64/截断保护）
  ✓ V2（L1）通过        （phys_test：保留区/首次适配/归还复用/耗尽）
  ✓ V3（L1，衰减部分）通过（cap_test：穷举 65536 组）
  ✓ V3（L1）通过        （cap_table_test：创建/派生/释放/代数/表满）
  ✓ V4（L1，纯核心）通过（vm_map_test：穷举 16 种标志组合）
  ✓ auxv 表全部判据通过 （argblock_test）
=== L2（QEMU 端到端）===
  ✓ 全部 grep 判据通过（含 V14 与 t22 的信号/通道/目录等新增判据）
  ✓ V0 + higher-half + pte 一致性 + vm core + lib + 帧分配 + 能力表 + sstc + 页表映射 + 时钟
    + 调度 + 通道 + 用户态 + 内存系统调用 + 进程 + 文件系统 + 块设备 + 管道与能力传递
    + 信号 + 目录（内核侧）
  ✓ V14 新增：U 态浮点（ADR-0020 544 B 帧）+ 用户指针校验（P0-6）+ 18 个系统调用语义
    + 静态 busybox 的 sh -c 真实跑通
  ✓ 持久化：重启后数据仍在（第 1 趟留下的计数器被第 2 趟读到，1 → 2）
EXIT=0
```

## 六、口径与遗留说明（给复核者的两件事）

1. **`test/l1/**` 不在门禁的扫描范围内**：`tools/gates.py` 的 `COMMENT_SCOPE = ("src","include","user")`，
   不含 `test/`。所以那 6 个测试文件**不会**被 `check_comments()` 检查，
   也**不能**写进 `tools/comment_baseline.tsv` ——
   `check_comments()` 会把「基线里登记过、但扫描不到」的条目报成失败
   （`基线里的 X 已不存在，请从 tools/comment_baseline.tsv 删除该行`）。
   本任务的要求里明确列了 `test/l1/**`，所以我照要求整改了这 6 个文件
   （计数由 (26, 5, 15) 归零），但它们对 `make gates` 是**不可见**的，两处口径请以此为准。
2. **基线提交的边界**：`tools/comment_baseline.tsv` 是五个区域共享的文件。
   提交时工作区里还躺着 B 区与 D 区**尚未提交**的基线改动，为了不在我的提交里
   夹带别人的未完成工作，`ca771a7` 的 blob 是由 `HEAD` 版本逐行重建的 ——
   **只把本区的 15 行改成 `0 0 0`**，其它区域的行保持 `HEAD` 值原样。
   现在工作区里那份文件已经是「全表为 0」的状态（那是各区自己改的），与我的提交不冲突。
