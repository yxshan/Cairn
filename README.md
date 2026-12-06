# Cairn

接手开发先读[项目契约](docs/项目契约.md)、[当前进度](docs/项目进度.md)和[接手指南](docs/接手指南.md)。运行 `make shell` 可在当前终端进入 Cairn 的 BusyBox 交互 shell。默认显示程序输出和必要的状态提示。Ctrl-C 中断前台命令或管道，空行 Ctrl-D 或输入 `exit` 退出。[终端试用与诊断选项](docs/v16/交互终端输出.md)

访问持久卷使用独立的数据启动入口。创建专用镜像和跨重启试用见 [N5.2 说明](docs/v15/N5.2-单文件保存闭环.md)。

**Cairn** is a monolithic capability OS written from scratch — C++20, RISC-V64, S-mode only,
running on QEMU `virt` with OpenSBI. Core idea: **everything is a capability**.

> Cairn：用石头一块块垒起来的路标。这个项目也是这样垒的 —— 每一块都放在能被后来者看见的地方。

---

## V14 的非交互运行基线

**真实的第三方静态二进制能跑起来**：静态链接的 busybox（musl，997,192 B）被 `execve` 到、
执行了它的 `sh`，完成了重定向、管道、内建命令、`for`/`while`/`if`、命令替换、`read` 循环、
`cd`/`pwd` 与 `trap`。验收记录见 [`docs/v1/verify/V14.md`](docs/v1/verify/V14.md)。

<!-- doc-numbers:begin -->
<!-- 本块由 tools/doc_numbers.py --write 生成，--check 校验；不要手改。 -->
- 判据（`user/b3.cpp` 的 `report(` 次数）：**256**
- `Makefile` 的 `grep -q` 条数：**116**
- 其中读 `build/run.log` 的行数：**115**
- `gate-audit` 的门禁模式数（去重后）：**113**
- `src/` 行数：**16128**
- `include/` 行数：**5193**
- `src/` + `include/` 行数（这是「源码」的默认口径）：**21321**
- 再加 `user/`：**27631**
- `test/` + `verify/` 行数：**9836**
- 全部 `.cpp/.hpp/.h/.S` 行数：**38148**
- F11 基线行数：**32**
- F4 基线行数：**49**
- 基线数据行数（不含注释头）：**81**
- 基线文件总行数（含注释头）：**85**
<!-- doc-numbers:end -->

上面这一块由 `python3 tools/doc_numbers.py --write` 生成、`--check` 校验。
**每一项都带口径**（哪些目录、算不算 `user/` 与测试）—— 旧版本这里写的是「约 29.7k 行」「判据 172 条」「gate-audit 94/94」，那些都是写下那一刻的快照，之后每改一行代码就失真一次，本轮已按脚本口径重写。

## 核心抽象：一切皆能力

没有 `uid`/`gid` 授权（`getuid` 恒 `ENOSYS`，那是设计）。能做什么由**持有的能力**决定：

```
fd（整数，能力的别名） → Slot_id → Slot{对象, 权利, 通用位, 代数}
```

- **不能伪造**：类型由编译器强制（`Cap<File>` 与 `Cap<Dir>` 是两个类型）。
- **只能收窄**：`cap_rights_limit`（本 OS 扩展，编号 1000）放大一律 `-EPERM` 且不改状态；
  `cap_rights_get`（1001）读回掩码。
- **路径不是字符串，是对目录能力的图遍历**：每一跳只能衰减。
- **POSIX 是视图**：fd 是能力的整数别名，所以 busybox 能跑，而不需要给它开特权。

相关决策：[ADR-0001 一切皆能力](docs/adr/0001-一切皆能力.md)、
[ADR-0014 派生基线](docs/adr/0014-Dir的派生基线.md)、
[ADR-0024 句柄的权利衰减](docs/adr/0024-句柄的权利衰减.md)、
[ADR-0026 实际授予按访问模式收窄](docs/adr/0026-openat的实际授予按访问模式收窄.md)、
[ADR-0027 路径深浅不得冒充权威](docs/adr/0027-路径深浅不得冒充权威.md)。

## 构建与运行

需要：LLVM/clang（本仓库用 22.x）、RISC-V 裸机工具链（`riscv64-elf-*`）、QEMU（`qemu-system-riscv64`）。

```bash
make                 # 构建 build/kernel.elf 与 build/kernel.bin
make test            # 起 QEMU 跑完整验收（约 6 分钟）
make gates           # 六段门禁：词法 / F1 符号级 / L1 AST / L4 台账 / trace / registry
make gate-audit      # 门禁自检：每条 grep 门禁必须【能绿也能红】（条数见 tools/doc_numbers.py）
make doc-numbers     # 校验 README 与验收记录里的数字与计算值一致（数字由脚本生成，不手写）
make trace-dump      # 从 QEMU 内存里导出内核事件环
```

macOS + Homebrew 的默认路径写在 `Makefile` 顶部；换平台改那几行即可。

## 这个仓库的特殊之处：它更在意"检查能不能失败"

一套判据全绿，只证明**整体没坏到底**，不证明**每个安全边界都有判据守着**。所以这里有：

| 机制 | 作用 |
|---|---|
| **`make gates`（六段）** | 词法约束、纯核心无效果调用（符号级）、函数规模与全局对象（AST）、台账自证、trace 结构、编号一致性 |
| **`make gate-audit`** | 反身检查：每条 `grep` 门禁都要证明它**能红**，不是摆设 |
| **变异矩阵** | 故意改坏实现，看哪条判据会红；红了才算"有守"。覆盖清单与「由谁守」的结论记在交接文档的变异矩阵一节，本轮整改又补了约 20 个函数 |
| **删行式体检** | 删掉源码里某一行，看门禁会不会发现 |

这套东西抓到过两个真缺陷（都发生在"以为已经验收完了"之后）：`openat` 的授权不看请求的
访问模式（只读打开却拿到可写能力）、`write_channel` 在环满时返回 0（POSIX 要求至少写一字节或回错误）。

## 有意不做的事（不是遗漏）

| 不做 | 原因 |
|---|---|
| **身份模型**（`uid`/`gid`） | 授权由能力承担；`getuid` 恒 `ENOSYS` 是设计，不是缺口 |
| **`Duplicate` 的执行** | 同主体复制不产生新权威；转交由 `Transfer` 在 `SCM_RIGHTS` 处把住 |
| **信号面的单条变异隔离** | 蹦床类变异天然级联，硬造判据比如实登记更糟 |
| **`on_user_ecall` 里的薄壳 case** | 62 个 case 里 53 个是「≤3 个有效行」的薄壳（「有效行」的口径见交接文档），搬出去净减 0 或为负 |
| 作业控制、持久化文件系统、动态链接、网络 | 不在 V14 范围 |

完整的"没做到的"清单在 [`docs/v1/verify/V14.md`](docs/v1/verify/V14.md) 的 §五、§六与关账声明里 —— **这一节不许空**，是项目的规矩。

## 文档

| 文件 | 内容 |
|---|---|
| [项目契约](docs/项目契约.md) | 系统定位、能力逻辑、关键属性、范围与保证 |
| [项目进度](docs/项目进度.md) | 当前实现、证据缺口、下一项工作与代码入口 |
| [接手指南](docs/接手指南.md) | 阅读顺序、开发、检查与交付 |
| [`docs/OS制作标准.md`](docs/OS制作标准.md) | 保留 S/C/F 编号的工程与接口细则，受项目契约约束 |
| [ADR 主题索引](docs/adr/README.md) | 已决设计、取代关系与变更依据 |
| [`docs/v1/verify/V14.md`](docs/v1/verify/V14.md) | V14 验收记录：偏离、覆盖边界、关账声明 |
| [历史分类索引](docs/history/README.md) | 旧计划、审计、整改、调研与原始证据；原路径保留 |
| [`docs/abi/`](docs/abi/) | syscall 编号表（Linux 生成表 + 本 OS 扩展表分开维护） |

## 许可

MIT，见 [`LICENSE`](LICENSE)。
