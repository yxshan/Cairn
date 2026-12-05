# Cairn 资源命名与能力授权调研

2026-12-05 · 源码基线 `e7cf841`。对应 [项目契约](../项目契约.md)、[全生命周期蓝图](../OS_BLUEPRINT.md)及[已有 N6 调研](Cairn-总体纲领调研依据.md#4-n6-初始授权和-abi)。本次为源码静态核对和外部一手资料对照。任何 N6 行为验收以将来的运行证据为准。

## 1. 与当前项目的契合度

**高度契合。建议采用资源命名、对象接口和访问权威相互独立的原则，保留 Unix 风格路径。** 现有 Unix 兼容行为与 N5 的持久数据卷都可沿用。原建议最值得纳入纲领的是两个取舍。资源具有名称时，程序应通过获授的目录或服务按名派生能力。已有对象能力也可以通过受控通道直接交给另一个程序。两者遵守 C2 的同一获取规则。[项目契约 C1–C5](../项目契约.md#21-核心不变式) · [ADR-0027](../adr/0027-路径深浅不得冒充权威.md)

| 建议 | Cairn 当前情况 | 对后续设计的含义 |
|---|---|---|
| 保留 `/` 和目录层级 | 归档、RAM 与 `/data` 已共享路径视图。fs 负责卷和对象，syscall 负责授权。 | 保留当前路径语法与目录组织。存储卷路由可继续独立演进。[fs 路由](../../src/fs/fs.cpp#L296) · [ADR-0035](../adr/0035-文件系统卷路由.md) |
| 权威来自所持能力 | 相对 dirfd 的文件操作使用该 Dir 能力的权利上界。显式打开的目录 fd 带对象身份，派生目录会继承上界内的权利。当前实现先得到实际路径，按起点能力检查权利。 | 这是可复用的授权基础。目录能力的对象范围与它携带的权限位需要一起约束解析，尤其是以后引入私有根时。[openat 起点](../../src/syscall/syscall_fs.cpp#L121) · [路径授权](../../src/syscall/syscall.cpp#L442) |
| 同一路径可随环境绑定不同对象 | 不同目录 fd 下的相对名字已有不同起点。绝对路径和 cwd 路径仍通过进程的 `root_dir_cap` 检查权利，底层路径以全局 `/` 组装。引导为普通进程授予全权根目录，普通 clone 继承根能力。 | `root_dir_cap` 当前不是独立路径视图的实现。收窄全局根的写权后，持有 Lookup 的进程仍能从整个可解析树获取读取能力。N6 的首个受限配置应明确选择初始根和 cwd，并从白名单建立 fd。[引导根授权](../../src/syscall/boot_selftest_proc.cpp#L339) · [普通继承](../../src/proc/proc.cpp#L395) |
| 对象可跳过路径转交 | Console 由引导直接授予 fd，IPC 已有匿名通道及受 Transfer 检查的 `SCM_RIGHTS`。进程控制存在以 PID 定位、以 `Process::Signal` 校验的入口。 | 可以用已有类型展示能力组合。设备、频道与服务可按需要提供名称入口，运行时权利由实际句柄承担。[终端与授权](../adr/0031-串口对象与输入等待.md) · [IPC 转交](../../src/ipc/channel.cpp#L161) · [进程信号](../../src/syscall/syscall_proc.cpp#L383) |

原建议中需要收紧的是“保留常见的 `.` 和 `..` 语义”。Cairn 当前的 `path_norm` 主要去除末尾斜杠，尚未提供通用的逐段父目录解析。`/data` 还明确禁用这两种名字。将来为目录能力开放父目录导航时，应先决定到达授权根时如何处理，以及经过挂载点和符号链接时怎样继续验证对象范围。当前可对受限入口明确拒绝尚未承诺的路径成分，并把错误行为列入验收。[path_norm](../../src/syscall/syscall_fs.cpp#L498) · [数据卷名校验](../../src/fs/core_data.cpp#L158)

两处源码差异应带入 N6：

- `execve` 读入路径后直接调用 `fs::open` 和 `entry_span`。该分支没有显式授权 `File::Execute`，也没有走文件打开的目录权利编排。这与已有 ADR 的目标有差异，且前次调研已登记为待核对。启动入口必须确保执行授权与子进程资源授予都经过检查。[execve 入口](../../src/syscall/syscall.cpp#L1111) · [ADR-0017 X8](../adr/0017-接口形状的七条裁决.md) · [已有 N6 调研](Cairn-总体纲领调研依据.md#4-n6-初始授权和-abi)
- 现有 `openat(O_CREAT)` 的新建分支读取 `p_create`，这一路没有同时核验 `p_lookup`。通用的 `resolve_path` 则在没有 Lookup 时清掉名字变更权。两者应对照 S3.7.4 的前置权利，核对包括 mkdir 和文件创建在内的同类操作。[openat_create](../../src/syscall/syscall_fs.cpp#L245) · [resolve_path](../../src/syscall/syscall.cpp#L488) · [工程标准 S3.7.4](../OS制作标准.md#s374-权利之间的关系)

## 2. 一手资料对照

| 系统或机制 | 资料证实的行为 | 对 Cairn 的参考价值 |
|---|---|---|
| Plan 9 | 进程可构造自己的文件名称空间，继承时可复制或共享，`bind` 和 `mount` 可把不同资源放到同一惯用路径。论文也把进程创建、共享内存保留为专门的机制。 | 工作空间可以复用熟悉的路径，让同名组织不同资源。Plan 9 的统一文件接口和名称空间组合属它自己的系统设计。Cairn 可借鉴组合方式并沿用自己的能力规则。[Plan 9 作者论文](https://9p.io/sys/doc/names.html) |
| Linux 挂载命名空间 | 隔离进程组看到的挂载列表，形成不同目录树视图。默认 `openat` 解析绝对路径时忽略 dirfd。 | 私有挂载视图与已持 fd 的权利都需按各自机制检查。保留当前 Linux 兼容入口的绝对路径约定，再为受限解析单独确定授权起点。[mount_namespaces(7)](https://man7.org/linux/man-pages/man7/mount_namespaces.7.html) · [openat2(2)](https://man7.org/linux/man-pages/man2/openat2.2.html) |
| Linux `openat2` | `RESOLVE_BENEATH` 把查找约束在 dirfd 之下并拒绝绝对路径。 `RESOLVE_IN_ROOT` 在单次调用内以 dirfd 为根解释绝对路径，根处 `..` 留在根。 `RESOLVE_NO_XDEV` 另行控制跨挂载点。 | 层级路径能承载不同的边界选择。将来若需要原生局部根，应以目录对象为解析起点，并把父级导航和跨卷作为各自的判据。Linux 这些选项属于参照设计。[Linux 内核路径查找文档](https://www.kernel.org/doc/html/latest/filesystems/path-lookup.html#resolution-restriction-flags) · [openat2(2)](https://man7.org/linux/man-pages/man2/openat2.2.html) |
| FreeBSD Capsicum | 可限制访问全局命名空间，并逐项收窄已打开的描述符。手册要求考量仍继承的资源，建议使用 `fexecve` 减少隐式取得的权威。原论文的 gzip 原型将受限输入和输出描述符交给压缩部分。 | N6 可以先以预打开的输入输出展示有实际用途的授权。兼容性须按真实程序验证，尤其检查它是否还需要自行按名打开其他资源。[FreeBSD cap_enter(2)](https://man.freebsd.org/cgi/man.cgi?query=cap_enter&sektion=2) · [cap_rights_limit(2)](https://man.freebsd.org/cgi/man.cgi?query=cap_rights_limit&sektion=2) · [Capsicum 论文 §4.3](https://www.usenix.org/legacy/events/sec10/tech/full_papers/Watson.pdf#page=9) |
| Genode | 父组件为每个子组件路由或拒绝服务会话。文档示例把一个文件系统会话的标签改写为 `/primary_user/`，服务端据此提供该目录作为会话根。另一示例在用户态组装了带局部 VFS 的 Unix 环境。 | 工作空间的“输入”“输出”“服务”可以是可信授予者解释的角色。解析后的目录或会话权利才供程序使用。服务路由与标签组织可先在用户态验证。[Genode init 官方文档](https://genode.org/documentation/genode-foundations/26.05/system_configuration/The_init_component.html) · [组件组合](https://www.genode.org/documentation/genode-foundations/26.05/components/Component_composition.html) |

## 3. 当前开发的落点

**N6 首个切片选择“显式授予的程序和句柄”。** 由受信启动者验证映像的执行授权，再交付一份有限的资源清单后发布子进程。初始清单可以只有输入读取、输出写入和必要的诊断 fd。现有兼容 Shell 的普通 fork 继承模式继续支持原场景。按清单授予可合法派生或继承的对象时沿用 C2，IPC 跨主体转交仍分别执行 Transfer 检查。建议用同一静态 BusyBox 的标准流工作负载做普通启动和受限启动对照，再用专门探针核对绝对路径、cwd、已授予 dirfd 上的相对查找、`..`、元数据、重新执行、继承 fd 和 IPC 转交的边界。逐项验证输入能读、输出确实写入、越界操作被拒绝和失败后资源归还。[N6 开发项](../项目进度.md) · [已有 N6 调研](Cairn-总体纲领调研依据.md#4-n6-初始授权和-abi)

**需要程序原样读取具名资源时，再试工作空间根。** 第一个对照可以把不同目录分别授予两个任务，让同一个相对名读出不同内容。只有当真实工具必须使用相同绝对路径时，再考虑让各自的 `/` 指向获授的目录对象。届时先定义根和 cwd 的身份及存活期、目录边界和跨卷策略，之后再评估名为 `/workspace` 的多资源合成视图。早期工作空间也可仅由用户态清单把可读输入、可写输出和服务端点组织起来。[总体蓝图](../OS_BLUEPRINT.md) · [Plan 9 作者论文](https://9p.io/sys/doc/names.html) · [Genode init 官方文档](https://genode.org/documentation/genode-foundations/26.05/system_configuration/The_init_component.html)

## 4. 可纳入总体纲领的文字

> Cairn 保留 Unix 风格路径，用名称和层级组织资源。持有的对象能力决定主体可对资源执行哪些操作。经目录或服务按名查找时，解析范围和派生权利都受已有授权约束。对象也可由程序直接持有和受控转交，无需预先拥有全局名字。工作空间以显式授予的目录、文件和服务端点组织任务，并使操作者能理解每项授权的来源与范围。
