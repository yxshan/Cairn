# 子代理 t16 — P0-4 可写 fs + `Dir`/`File` 权利层：实施方案（本轮未实现，交接给下一次尝试）

> **本轮结论：没有动实现代码。** 原因是**上下文预算**：本会话已经连续交付 t6/t10/t11/t13/t15
> 五轮实现与修复，到本轮时剩余预算不足以支撑"改 6~8 个文件 + 数个 3 分钟 QEMU 调试循环"。
> 按契约的硬性约束 7（上下文吃紧就先提交并报告）与规模纪律（宁可分次交），
> 本轮的交付物是**这份可直接执行的方案**，而不是一个半破的树。
> 本文里所有"现状"的行号都是本轮**一手核对**过的。

---

## 0. 一句话目标

让 V14 的四条判据在**真实 busybox 的 shell** 里成立：

```
> new        （新文件）
touch        （已存在文件，大小不变）
>> file      （追加）
> existing   （截断覆盖）
```

---

## 1. 现状（一手核对）

| 事实 | 位置 |
|---|---|
| `fs` 是只读 CPIO，文件内容零拷贝指向内核镜像里的归档 | `include/kernel/fs/fs.hpp:12`、`src/fs/fs.cpp` |
| `openat` 只做绝对路径**精确字符串匹配**（没有目录遍历） | `src/fs/fs.cpp:52-70` |
| 目录是从名字**导出**的（归档里没有目录条目） | `src/fs/fs.cpp:160-273` |
| `openat` 的 `flags` 只用来判定"写意图 ⇒ `-EROFS`" | `src/syscall/syscall.cpp` 的 `case Nr_openat`（`k_write_intent` 那一段） |
| `fd_write` 对 `kind == 1`（文件）**无条件** `-EROFS` | `src/syscall/syscall.cpp` 的 `fd_write` |
| `File_obj::R` 只有 `Read/Write` | `include/kernel/fs/fs.hpp:29` |
| `cap::Kind::Dir` 在枚举里，但**没有 `Dir_obj`**、没有任何地方铸过 `Dir` 能力 | `include/kernel/cap/space.hpp` |
| 引导期不铸造 `Dir` 能力 | `src/syscall/boot_seq.cpp`（`create_root(...)` 那一行） |
| fd 0/1/2 已是真表项（控制台），`dup3`/`fcntl(F_DUPFD_CLOEXEC)` 可用 | t13/t15 的结论 |

---

## 2. 存储层：RAM overlay（不改归档格式）

新建 `src/fs/overlay.cpp` + 在 `include/kernel/fs/fs.hpp` 里加接口。

```cpp
/* 覆盖层条目（固定表，Max_overlay = 32）。
 * 名字按归档的绝对路径形式存（"/f"），mode 用归档的同一套约定。 */
struct Overlay {
    bool      used = false;
    char      name[64] = {};
    lib::u64  size = 0;
    lib::u64  cap_pa = 0;        // 数据帧的物理地址（每文件最多 4 页 = 16 KiB）
    lib::u64  pages = 0;         // 已分配的帧数
    lib::u32  mtime = 0;
};
```

**可见性规则（唯一入口点）**：`fs::open` / `fs::is_dir` / `fs::dir_item` / `fs::dir_path`
**先查 overlay，再查归档**；同名时 overlay 覆盖归档。这就是 `>> existing` 与 `> existing` 的路径。

**API 形状（建议）**：

| 函数 | 语义 |
|---|---|
| `fs::writable_lookup(path)` / `fs::writable_create(path, mode)` | 查/建 overlay 条目（后者分配条目 + 第一帧） |
| `fs::write_at(entry, off, buf, n)` | 追加/覆盖写；**超 16 KiB 回 `-EFBIG`**（明确登记的上限） |
| `fs::truncate(entry)` | `size = 0`（帧留着复用） |
| `fs::unlink(path)` | 置 `Free` 并把帧还给 `vm`（留给第三波的 `unlinkat`） |
| `fs::set_mtime(entry, now)` | 时间戳由 `syscall` 传进来（`fs ✗ arch`，ADR-0014/`03 F6`） |

**持久性边界（必须写进验收记录）**：overlay 是**内存态**，同一次启动内可见，
**不跨重启**（`make test` 的两趟持久化判据仍只覆盖块设备/计数器那条路径）。

---

## 3. 权利层（ADR-0014，不能省）

| 需要 | 形状 |
|---|---|
| `Dir_obj` | 7 权利 `Lookup/Read/Create/Unlink/Write/RenameSource/RenameTarget`；`static_assert` 与 S3.7.2 同步 |
| `File_obj::R` | 扩到 `{Read, Seek, GetAttr, Execute, Write, Truncate}` |
| 引导期铸造 | 为 PID 1 铸 `Cap<Dir>`（`/`）——就是 `boot_seq.cpp` 里 `create_root` 那一处的旁边 |
| `openat` 的派生基线 | 按 ADR-0014 §2.2：只读打开 ⇒ `Lookup`；写既有文件 ⇒ `Lookup + Write`；创建 ⇒ `Create` |
| `umask` | 固定 `022`（`umask`(166) 范围外），创建时 `mode & ~022` |

**判据必须是"没有权利时失败"**，不是"有权利时成功"：ADR-0014 §2.3 明确
"未持 `Dir::Write` 时写既有文件 ⇒ `EACCES`，这是模型正确工作"。

---

## 4. 验收判据（S6.8 三条自检逐条落地）

### 4.1 四条主判据（**必须经 busybox 的 sh**，原始日志行）

建议用 `verify/v14/t16_redirect_fs.cpp`（照 `t13_redirect.cpp` 的管道捕获写法）跑这些脚本：

| 判据 | busybox 脚本 | 期望 |
|---|---|---|
| `> new` | `echo hi > /f1` 然后 `busybox cat /f1` | `cat` 输出 `hi` |
| `touch` | `touch /f1`（已存在）然后 `busybox cat /f1` | 内容仍 `hi`、`busybox ls -l /f1` 大小不变 |
| `>> file` | `echo more >> /f1` 然后 `busybox cat /f1` | `hi` + `more` |
| `> existing` | `echo again > /f1` 然后 `busybox cat /f1` | 只剩 `again`（**截断**） |

> ⚠️ **`cat` 必须写成 `busybox cat`**：initramfs 里只有 `/bin/busybox`（外加 t8/t13 时代加的
> `/bin/echo` `/bin/ls` `/bin/chain` `/bin/fp` `/bin/b3` `/bin/fault` `/bin/cloexec`），
> **没有 `/bin/cat`**、没有 applet 别名表 ⇒ `sh -c 'cat /f'` 会 `cat: not found`（exit 127）。
> 这不是内核的锅，但会让判据假红/假绿 —— 要么用 `busybox cat`，要么在 initramfs 里加别名条目。

### 4.2 S6.8 自检 1（更深一层：组合与重复）

* 同一条命令**连跑两次**（`echo a > /f2; echo a > /f2` ⇒ 第二次仍是截断语义，不是追加）；
* `> f` 之后再 `>> f`（截断 vs 追加**必须能区分**：先 `echo x > /f3`、再 `echo y >> /f3` ⇒ 内容是 `x`+`y`）；
* 重定向**与管道同时用**：`echo piped | busybox cat > /f4`（管道 + 重定向同一条命令行）；
* **已存在**分支与**新**分支都要有判据（`/f1` 走两条路径各一次）。

### 4.3 S6.8 自检 2（失败路径不得改变状态）

| 判据 | 脚本 | 期望 |
|---|---|---|
| 不可创建的目录 | `echo x > /nosuchdir/f` | 非 0 退出 + errno `ENOENT`；**`ls /nosuchdir` 不存在**（不留下半个文件） |
| 超上限写 | `echo <20 KiB> > /f5` | 明确错误（`-EFBIG`/`EACCES` 之一，写清选哪个），且 `busybox ls -l /f5` 的**大小不变** |
| 只读来源 | 对归档里的既有文件（如 `/hello.txt`）无 `Write` 权利时写 ⇒ `EACCES`/`EROFS` | **不得**静默改用 overlay 覆盖归档（那等于绕过只读边界） |

### 4.4 "同一次启动内可见"

`echo x > /f; busybox cat /f` 必须一致（一条脚本里做），并在说明里写清 §2 的持久性边界。

---

## 5. 门禁与变异实验（每条门禁都要能红）

新增门禁（`Makefile` 的 test-l2）建议 grep：
`t16: > new 成立`、`t16: touch 保持内容`、`t16: >> 追加`、`t16: > existing 截断`、
`t16: 重复执行仍是截断`、`t16: 管道+重定向`、`t16: 失败不留半文件`、`t16: 超上限大小不变`、
`t16: 无 Write 权利 ⇒ EACCES`、`t16: 写后立即读一致`。

变异实验（每条都要跑一次"改回缺陷版 ⇒ 配方非 0 ⇒ cmp 证还原"）：
把 `openat` 的 `O_TRUNC` 处理去掉 ⇒ 只有"截断"那条红；把 `O_APPEND` 退化成"从 0 写" ⇒ 只有"追加"那条红；
把 `Dir::Write` 的检查去掉 ⇒ 只有"无权利 ⇒ EACCES"那条红。
**每条变异后都要 `rm -f <被改文件>.o && make`**（t15 踩过：只 `make FAST=1` 不会让 `run.sh` 的变体内核吃到改动，
`run.sh` 是从 `make -Bn all` 的对象清单再链接的）。

---

## 6. 建议的施工顺序（每步都能独立验证）

1. **`File_obj` 权利扩展 + `Dir_obj` + 引导期铸造**（不动 openat 语义）⇒ `make test` 应保持全绿。
2. **overlay 存储层**（`fs::writable_*`）+ `fs::open` 的查找顺序改造 ⇒ 先用 L1 单测/探针验证"overlay 覆盖归档"。
3. **`openat` 的 flags 与派生基线**（`O_CREAT`/`O_TRUNC`/`O_APPEND` + `Lookup/Write/Create`）⇒ 四条主判据开始成立。
4. **`fd_write` 的写路径**（经 overlay）+ 失败路径（不留半文件、超上限）。
5. **判据与门禁**（§4/§5），逐条把红测出来。
6. 说明文档：`docs/v1/子代理-t17-可写fs-实现说明.md`（含持久性边界与上限）。

---

## 7. 本轮的诚实清单

* **没有**改任何实现代码、没有加探针、没有动 Makefile —— 因为预算不够，写一半会留下破树。
* 本文的所有"现状"结论都来自本轮**实际读到的**源码行（§1 的表），不是转述。
* 已知的两处"会绊人的坑"已写进 §4.1（`cat` 需要 `busybox cat` 或别名）与 §5（变异后要 `rm -f <file>.o`）。
* 剩余的第二波之外的工作（B3-2 的 `utimensat`、B3-3 的管道正确性、B3-4 的 `mkdirat`/`unlinkat`/`chdir`/`mprotect`/`tkill`、
  B3-5 的 `renameat2`、P0-9 的 musl 信号蹦床）不在本文范围。
