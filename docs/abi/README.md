# 平台与 ABI 事实资料

> **本目录的口径**：**平台与 ABI 的来源事实，不是程序支持清单**。两类内容：
>
> | 文件 | 类别 | 性质 |
> |---|---|---|
> | [riscv64-syscalls.tsv](riscv64-syscalls.tsv) | **生成产物** | 由 `tools/gen-syscalls.sh` 产出，**请勿手改**；`--check` 供 CI |
> | [offline-facts.md](offline-facts.md) | **实测事实** | M0 期间对 QEMU / 设备树 / 内核头文件的本机实测；每条区分「本机实测 / 原文 / 转述」 |
>
> **两者同为「输入」而非「结论」**：标准与 ADR 引用它们，它们本身不规定做法。
>
> （口径由队长在 t9 提出冲突后裁定：原表述只说「生成产物的宿主目录」，不足以容纳实测事实文档。）


> **性质**：**生成产物的宿主目录**。目录内的表由脚本产出，**不具规范效力**；产品承诺见[项目契约](../项目契约.md)，工程细则见[制作标准](../OS制作标准.md)。
> **产物的地位**：标准 **S5.3**（v2.10）规定「清单以**编号**为主键；**编号不手写在本标准里**，权威来源是内核 ABI 头文件，由脚本生成」。
> 本目录就是那句话的落地：`tools/gen-syscalls.sh` → `docs/abi/riscv64-syscalls.tsv`（纳入版本控制）。
> **依据**：标准 S5.2 / S5.3、[ADR-0013](../adr/0013-S5.3的syscall清单修订.md)；关闭 `docs/M0-待实测与待定项.md` 的 **A2** 与 **A5**。
> **更新日期**：2026-10-12

---

## 1. 产物与格式

文件：`docs/abi/riscv64-syscalls.tsv`（制表符分隔）。前若干行以 `#` 开头，是**表头**，写明来源、取得方式、生成日期与检查结论；其后是列头与数据行。

| 列 | 含义 |
|---|---|
| 1 `编号` | riscv64 的系统调用号（十进制）。主键。`—` 表示"该项在 ABI 中不存在"的显式标记行（见 §4） |
| 2 `ABI 名` | 内核 UAPI 的名字（`__NR_` 前缀已去掉），如 `openat`、`renameat2` |
| 3 `用途` | 仅对 S5.3 承诺的 38 项给出（取自 S5.3 的分组）；其余一律 `范围外`（依据 S5.3「范围之外的 syscall 一律返回 `ENOSYS`」）。**这不是逐调用的语义描述** |
| 4 `在S5.3承诺集` | `yes` / `no` |
| 5 `备注` | 特例说明；缺失项在此写 `MISSING: …` |

**刻意的排除**：`__NR_syscalls`（= 计数，不是可调用项）不入表，只在表头注明。`__NR_arch_specific_syscall`(244) 入表并标为"号段起点"（它本身不是可调用项）。

**行数**：327 行数据（325 个来自 `asm-generic/unistd.h @ v6.18` + 2 个 riscv 私有号 258/259）。编号唯一且升序。

---

## 2. 数据来源

| 角色 | 来源 | 取得方式 | 内容锚定 |
|---|---|---|---|
| **权威** | Linux 内核 UAPI `include/uapi/asm-generic/unistd.h` @ 标签 **v6.18** | `curl -sSL 'https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/plain/include/uapi/asm-generic/unistd.h?h=v6.18'` | SHA-256 `3e926f0eb23613d1293a8cae1db5a58dcdd575304e9ac75e5b492a8bf205c13f` |
| 交叉核对 1 | musl `arch/riscv64/bits/syscall.h.in` | `curl -sSL 'https://git.musl-libc.org/cgit/musl/plain/arch/riscv64/bits/syscall.h.in'` | SHA-256 `8768925c6a0ab18e181513211f2a1eddff11da689eac3b23e39fdb1943189760` |
| 交叉核对 2 | `libc` crate 0.2.180 `src/unix/linux_like/linux/gnu/b64/riscv64/mod.rs`（303 条） | `curl -sSL 'https://static.crates.io/crates/libc/libc-0.2.180.crate'`（`tar xzf`） | SHA-256 `bcc35a38544a891a5f7c865aca548a982ccb3b8650a5b06d0fd33a10283c56fc` |
| 补充来源 | riscv 私有号 **258** `riscv_hwprobe` / **259** `riscv_flush_icache` | 见 §7（A5） | 不在这三个文件里，故单列 |
| 附带来源 | `include/uapi/linux/fcntl.h` @ v6.18（`AT_REMOVEDIR` / `AT_SYMLINK_NOFOLLOW`，用于 §6 的"无编号名字落到哪"） | `curl -sSL 'https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/plain/include/uapi/linux/fcntl.h?h=v6.18'` | SHA-256 `d58b0d209a572c4351757404252bf0bb398cabf1879b52bdd27497a2eeea87ba` |

**为什么权威源是内核头文件而不是 musl/glibc**：riscv64 的编号属于**内核 ABI**；musl 与 `libc` crate 是**用户态可见子集**（303 / 326 条），会缺号（例：`renameat`、`riscv_flush_icache` 都不在其中）。S5.3 已明确"权威来源是内核 ABI 头文件"。

**为什么用 C 预处理器而不是正则**：该头文件里有 `#if __BITS_PER_LONG == 32 || defined(__SYSCALL_COMPAT)`、`#ifdef __ARCH_WANT_NEW_STAT`、`#ifdef __ARCH_WANT_RENAMEAT` 等条件，且 `__NR_lseek`/`__NR_mmap`/`__NR_fstat` 等是 `__NR3264_*` 的**别名**。正则抽不出 riscv64 的真实集合；`tools/gen-syscalls.sh` 用
`cc -E -dM` 列出全部 `__NR_*`，再让预处理把每个名字**展开成数值**（两遍法），模型为 **LP64 + `!__SYSCALL_COMPAT` + `CONFIG_COMPAT` 关闭**，并带上 `arch/riscv/include/asm/unistd.h` 为 LP64 定义的 `__ARCH_WANT_NEW_STAT` / `__ARCH_WANT_SET_GET_RLIMIT` / `__ARCH_WANT_MEMFD_SECRET` / `__ARCH_WANT_SYS_CLONE`。

**独立核对结果（本轮实测）**：内核表与 musl 的 riscv64 表**共有 325 个名字，编号零冲突**；`libc` crate 的 303 条同样零冲突。三个来源只存在"只增不改"的尾部差异（§8）。

---

## 3. 如何重新生成

**默认（离线、确定）**：使用脚本内嵌的编号快照，不联网；同一快照的两次运行**逐字节相同**（生成日期默认取快照日期，故不引入时间变量）。

```sh
tools/gen-syscalls.sh                 # 写 docs/abi/riscv64-syscalls.tsv
tools/gen-syscalls.sh --stdout        # 只打印，不落盘
tools/gen-syscalls.sh --check         # 只比对（见 §4）
```

**从本机真实头文件重算**（快照的原始产生方式；需要 `cc`/`gcc`/`clang` 之一）：

```sh
mkdir -p .cache/abi
curl -sSL 'https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/plain/include/uapi/asm-generic/unistd.h?h=v6.18' \
  -o .cache/abi/asm-generic-unistd.h
tools/gen-syscalls.sh --from-kernel=.cache/abi/asm-generic-unistd.h --check
```
> 注：上面的取数 URL 请以脚本内 `KERNEL_URL` 常量为准（脚本里是完整可用的地址）。用**同一个 v6.18 头文件**重算时，产物应与磁盘上的表**逐字节相同**（本轮已验证）。

**刷新到新内核版本**（改来源的流程）：
1. 取新头文件 → `tools/gen-syscalls.sh --from-kernel=<新文件>`；
2. 脚本会**显式报告差异**（不会静默通过），并打印前 20 行 diff；
3. 人工审阅：只允许**追加**新编号，**不允许**已有编号变动（ABI 冻结）——出现改动即为红旗，须查证；
4. 把新的 `KERNEL_TAG` / `KERNEL_URL` / `KERNEL_SHA` 与内嵌快照更新进 `tools/gen-syscalls.sh`；
5. 重新生成产物并提交；`--check` 会因为来源注释行变化而失败，这正是**强制审阅**的机制。

---

## 4. CI 该比对什么

四个门禁，都是确定性的、不需要网络的（除门禁 3 的取数）。以下命令均已在本机实测通过。

**门禁 1 — 产物无漂移（含来源行）**：
```sh
tools/gen-syscalls.sh --check        # 期望退出码 0；!=0 说明产物被手改或脚本/快照被改
```
比对时**只忽略** `# 生成日期:` 一行；来源 URL、SHA-256、检查结论与全部数据行都参与比对——所以"改了来源常量却没重新生成"也会被抓到。

**门禁 2 — 形状、唯一性、38 项**：
```sh
awk -F'\t' '
  /^#/ { next }
  { first++
    if (first==1) { if ($1!="编号"||$2!="ABI 名"||$3!="用途"||$4!="在S5.3承诺集"||$5!="备注") { print "表头不符"; bad=1 }; next }
    if (NF!=5) { print "列数不为 5（第 " first " 行）"; bad=1 }
    if ($4=="yes") yes++
    if ($1 ~ /^[0-9]+$/) { n++; if ($1 in seen) { print "重复编号 " $1; bad=1 } seen[$1]=1
                          if (prev!="" && $1+0<=prev) { print "编号未升序: " $1; bad=1 } prev=$1+0 } }
  END { if (yes!=38) { print "S5.3 行数=" yes "（应为 38）"; bad=1 }
        if (n!=327) { print "数据行数=" n "（应为 327）"; bad=1 }
        if (bad) exit 1; print "OK: " n " 行数据，S5.3 " yes " 行" }' docs/abi/riscv64-syscalls.tsv
```

**门禁 3 — 与 musl 的独立交叉核对**（允许一方独有的名字；**共有名字的编号必须相同**）：
```sh
mkdir -p .cache/abi && curl -sSL 'https://git.musl-libc.org/cgit/musl/plain/arch/riscv64/bits/syscall.h.in' -o .cache/abi/musl-riscv64.h.in
grep -E '^#define[[:space:]]+__NR_[A-Za-z0-9_]+[[:space:]]+[0-9]+[[:space:]]*$' .cache/abi/musl-riscv64.h.in \
  | awk '{ n=$2; sub(/^__NR_/,"",n); print n"\t"$3 }' | sort > .cache/abi/musl.tsv
awk -F'\t' '
  NR==FNR { if ($1 ~ /^[0-9]+$/ && NF>=2) k[$2]=$1; next }
  { if ($1 in k) { shared++; if (k[$1] != $2) { print "冲突: " $1 " 表=" k[$1] " musl=" $2; bad=1 } } else only++ }
  END { if (bad) exit 1; print "OK: 共有 " shared " 个名字，编号全部一致；仅 musl 有 " only " 个" }' \
  docs/abi/riscv64-syscalls.tsv .cache/abi/musl.tsv
```

**门禁 4 — A2 名单必须仍然"不存在"**：产物表头已逐条列出（`#   MISSING  renameat → renameat2 276` 这类行）。若其中之一**意外出现**，脚本以退出码 5 失败——那意味着 S5.2 的名字→编号口径需要复核：
```sh
tools/gen-syscalls.sh --stdout >/dev/null; echo "exit=$?"   # 期望 0；5 = A2 名单意外存在
```

**不在 CI 里做的比对**：不要求本表与 musl/`libc` crate 的行数相同——它们是用户态子集，行数必然不同（见 §8）。

---

## 5. `--extra-name` 与缺失项标记的演示

S5.3 的 38 项**全部存在**，所以正常产物里没有缺失行。缺失标记机制用一个**真的不存在**的名字演示：

```sh
tools/gen-syscalls.sh --stdout --extra-name=renameat | tail -1
# —	renameat	MISSING: 不在 riscv64 ABI 表中	no	由 --extra-name 要求存在
tools/gen-syscalls.sh --stdout --extra-name=renameat >/dev/null; echo $?   # 4
```
S5.3 承诺项若缺失，同样会在**表尾**以 `编号 = —` 的显式行出现（`备注` 写 `MISSING: 不在 riscv64 ABI 表中`），**不会静默跳过**，且脚本以退出码 4 失败。

---

## 6. A2：S5.3 里有多少个名字在 riscv64 上没有编号

**结论：当前 S5.3（v2.10）承诺的 38 项里，缺编号的是 0 项。**

38 项在 ABI 中逐个核实存在（`read`63 `write`64 `close`57 `lseek`62 `openat`56 `getdents64`61 `newfstatat`79 `fstat`80 `mkdirat`34 `unlinkat`35 `renameat2`276 `getcwd`17 `chdir`49 `brk`214 `mmap`222 `munmap`215 `mprotect`226 `clone`220 `execve`221 `exit`93 `exit_group`94 `wait4`260 `getpid`172 `getppid`173 `set_tid_address`96 `rt_sigaction`134 `rt_sigprocmask`135 `rt_sigreturn`139 `kill`129 `tkill`130 `pipe2`59 `dup`23 `dup3`24 `ioctl`29 `sendmsg`211 `recvmsg`212 `clock_gettime`113 `nanosleep`101）。
> 这是因为 ADR-0013 §一 已把 S5.3 的名字改写成 riscv64 实际存在的变体；S5.3 v2.10 的表里**已经不含** `open`/`fork`/`pipe`/`dup2`/`mkdir`/`unlink`/`rename` 这些 POSIX 名。

**缺编号的是"POSIX 名字层"**（S5.2 的口径表与 ADR-0013 §1.1 记录的那一组）。逐条如下，全部经生成表核实：

| POSIX 名 | 在 riscv64 ABI 中 | 实际 ABI 名 | 编号 | 出处 |
|---|---|---|---|---|
| `fork` | **无编号** | `clone` | 220 | S5.2 口径、ADR-0013 §1.1 |
| `open` | **无编号** | `openat` | 56 | 同上 |
| `pipe` | **无编号** | `pipe2` | 59 | 同上 |
| `dup2` | **无编号** | `dup3` | 24 | 同上 |
| `mkdir` | **无编号** | `mkdirat` | 34 | 同上 |
| `unlink` | **无编号** | `unlinkat` | 35 | 同上 |
| `stat` | **无编号** | `newfstatat` | 79 | 同上 |
| `lstat` | **无编号** | `newfstatat`（`AT_SYMLINK_NOFOLLOW`） | 79 | 同族（`stat` 的伴随） |
| `rename` | **无编号** | `renameat2` | 276 | ADR-0013 §三·补 |
| **`renameat`** | **无编号** | `renameat2` | 276 | **本轮核实，见下** |
| `chmod` | **无编号** | `fchmodat` | 53 | ADR-0013 §1.1 |
| `chown` | **无编号** | `fchownat` | 54 | 同上 |
| `seteuid` | **无编号** | `setresuid` | 147 | 同上 |
| `rmdir` | **无编号** | **无变体**（S5.3 已列为范围外） | — | S5.3 范围外清单 |
| `umount` | **无编号** | `umount2` | 39 | 同上 |
| `link` | **无编号** | `linkat` | 37 | 同上 |
| `symlink` | **无编号** | `symlinkat` | 36 | 同上 |

**关于 `renameat`（03-fs 与 06-entry 的报告）——核实结论：`renameat` 在 riscv64 上确实不存在，只有 `renameat2`(276)。**

三条相互独立的证据：
1. **内核头文件**：`#define __NR_renameat 38` 被 `#ifdef __ARCH_WANT_RENAMEAT` 保护（`asm-generic/unistd.h` v6.18），而 riscv64 的 `arch/riscv/include/asm/unistd.h` **没有**定义 `__ARCH_WANT_RENAMEAT`——所以在 riscv64 的预处理结果里 `__NR_renameat` 根本不存在（本表的生成方式就直接体现了这一点：用 C 预处理器而不是正则，才不会把 38 误收进来）；
2. **musl** `arch/riscv64/bits/syscall.h.in`：无 `__NR_renameat`，有 `__NR_renameat2 276`；
3. **`libc` crate** 0.2.180 riscv64：无 `SYS_renameat`，有 `SYS_renameat2 = 276`。

⇒ S5.3 承诺 `renameat2`(276) 是**正确**的；ADR-0013 §三·补 的勘误（"`renameat`(38) 查不到，只有 `renameat2`(276)"）**成立且现在有了一手机理**。顺带更正 `docs/M0-待实测与待定项.md` A2 行里列出的"已知至少 7 个"名单：真正的缺编号名字是 **17 个**（上表），其中 **16 个有 ABI 变体**，**1 个（`rmdir`）既无编号也无同名变体**——它落到 `unlinkat`(35) + `AT_REMOVEDIR`（0x200）。同理 `lstat` 落到 `newfstatat`(79) + `AT_SYMLINK_NOFOLLOW`（0x100）。

> 两个 `AT_*` 常量的一手来源：`include/uapi/linux/fcntl.h @ v6.18`（`AT_REMOVEDIR 0x200`、`AT_SYMLINK_NOFOLLOW 0x100`、`AT_FDCWD -100`），取数与头文件 SHA-256 见 §2 的取数方式。

---

## 7. A5：`riscv_flush_icache` 是否存在、`execve` 的指令缓存一致性

**存在，编号 259。**

- **存在性（一手）**：`arch/riscv/kernel/sys_riscv.c` 有 `SYSCALL_DEFINE3(riscv_flush_icache, uintptr_t start, uintptr_t end, uintptr_t flags)`（取数：`curl -sSL 'https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/plain/arch/riscv/kernel/sys_riscv.c'`）。
- **编号（一手 + 一手）**：它是 **体系结构专用号**，不在 `asm-generic/unistd.h` 里。基址 `__NR_arch_specific_syscall = 244`（`asm-generic/unistd.h`）；kernel v5.10 的 `arch/riscv/include/uapi/asm/unistd.h` 写着 `#define __NR_riscv_flush_icache (__NR_arch_specific_syscall + 15)`；musl 当前的 riscv64 表写着 `__NR_riscv_flush_icache (__NR_sysriscv + 15)`，其中 `__NR_sysriscv __NR_arch_specific_syscall`。⇒ **244 + 15 = 259**。（同段的 `__NR_riscv_hwprobe = 244 + 14 = 258`，其存在性见 `arch/riscv/kernel/sys_hwprobe.c` 的 `SYSCALL_DEFINE5`。）
- **语义**：`flags` 只允许 `SYS_RISCV_FLUSH_ICACHE_ALL`（= `..._LOCAL`（1）），否则 `-EINVAL`；地址范围参数"仅为向前兼容，内核目前不使用"。它刷的是**当前 mm** 的指令缓存（可只刷本线程或全部线程）。

**`execve` 需要另找什么手段保证指令缓存一致性 —— 不需要找用户态手段，责任在内核侧：**

1. RISC-V 的 `fence.i` 由**将要执行该代码的那个 hart** 执行才有效；且用户态无法处理"内核可能把进程调度到另一个 hart"的情形——这正是 `riscv_flush_icache` 存在的原因（见上面的内核注释）。因此**它不能成为 `execve` 的前置条件**。
2. 内核在装载 ELF 段后自行刷指令缓存：`arch/riscv/include/asm/cacheflush.h` 把 `flush_icache_range()` 定义为 `flush_icache_all()`（RISC-V **没有**局部 icache 刷新指令，只能整刷），其最终落到 `local_flush_icache_all()` = `asm volatile ("fence.i" ::: "memory")`；SMP 下再用 `sbi_remote_fence_i` / IPI 通知其它 hart。
3. **对本项目（v1，单 hart，S1.3 排除 SMP）的落地**：装载完 ELF（写代码页）之后、返回用户态（`sret`）之前，在**同一个 hart** 上执行一次 `fence.i` 即可满足；同时地址空间切换的 `sfence.vma` 走同一条路径（属 `vm`/`arch`，不在本表范围）。
4. **259 要不要在 v1 实现**：它**不是 `execve` 的依赖**，只在用户态 JIT／自修改代码时需要。`busybox` 不会调用它。建议（**待定，需入口子系统裁定**）：按 S5.3「范围之外一律 `ENOSYS`」返回 `ENOSYS`；或实现为返回 0 的空操作。本表已收录 259（标 `no`），以便将来启用。

---

## 8. 已知的来源局限

1. **锚定在标签而非 commit**：`git.kernel.org` 的 `plain` 视图按标签取文件，未取得该头文件对应的 commit id；故用 **SHA-256 锚定文件内容**（表头有记录）。要换成 commit 级锚定，需改用 `cgit` 的 commit 链接。
2. **riscv 私有号 258/259 的来源弱于主体**：它们不在 `asm-generic/unistd.h` 中，当前 mainline 的该定义在**生成流程**里（`arch/riscv/include/uapi/asm/Kbuild` 的 `syscall-y += unistd_64.h`），无法从 `plain` 视图直接取到那一行。因此：**259 的编号**来自 kernel v5.10 的显式 `#define` + 当前 musl 的一致定义；**258 的编号**只来自当前 musl 的一手文件。两者的**存在性**都由内核源码证实；**编号**属"一手文件 + 结构推导"，不是单一文件直读。若将来拿到 mainline 的 `unistd_64.h` 生成物，应替换为直读。
3. **快照是内核 ABI，不是用户态可见子集**：本表 327 行 ⊃ musl 的 326 行 ⊃ `libc` crate 的 303 行。用户态看不见的编号（如 `renameat` 若存在、`riscv_flush_icache`）在本表里可能有或没有，取决于内核是否定义——两者都不矛盾。
4. **只增不改的尾部差异（实测）**：mainline 比 v6.18 多 `listns`470 / `rseq_slice_yield`471 / `fchroot`472；musl 比 v6.18 多 `listns`470。三源共有名字的编号**零冲突**。新编号都是 `范围外`，故对本项目 v1 的 38 项**无影响**。
5. **只覆盖 LP64 非 compat 视角**：本表是 `__BITS_PER_LONG == 64` 且 `!__SYSCALL_COMPAT` 的产物，不含 32 位变体（`__NR3264_*` 的 32 位分支）。riscv64 内核若开 `CONFIG_COMPAT` 会有另一张 32 位表——v1 不在范围内。
6. **`用途` 列不是语义文档**：只有 S5.3 的 38 项有分组用途，其余是 `范围外` 的机械标注；不要把它当成 syscall 语义参考。
7. **网络已实测的约束**：`raw.githubusercontent.com` 被 DNS 阻断、`github.com` 的 blob 视图超时，故取数走 `git.kernel.org` / `git.musl-libc.org` / `static.crates.io`。**若这些也不可达，脚本仍能离线工作**——这正是内嵌快照存在的理由（代价：快照之外的新编号需要人工刷新，见 §3）。

---

## 9. 不要手改产物

`docs/abi/riscv64-syscalls.tsv` 是**生成产物**：手改会被 `--check` 抓出来（门禁 1）。要改内容，改 `tools/gen-syscalls.sh` 的内嵌快照与来源常量，然后重新生成——这也是标准 S5.3「**手抄的数字必然腐烂**」那句话的执行方式。
