# v1 调研 05：通信（`ipc`）+ 能力表（`cap`）
> **性质**：调研文档，**不具效力**（README §一 层级 4）。**接口全部是草案**，要成为契约须走 S7.1 → S7.4。
> **只引条款号，不复述标准原文**；外部事实给一手来源路径，拿不到的写「未找到一手来源」。
> **依据**：标准 **S3.1 / S3.2 / S3.4 / S3.5 / S3.7（R1–R6、S3.7.4、S3.7.5）**、S4.1–S4.7、**S5.1–S5.4**、S6.2–S6.6、附录 D.1/D.3、附录 E.2/E.12/E.14；**ADR-0006**（核心依据）、ADR-0003、ADR-0004、ADR-0007。
> **同时审查**：`docs/设计参考-子系统实现.md` §1、§6、§7 —— 发现的问题集中在 §5.2。
> 本文件全部 C++ 片段已连同 `lib` 的桩类型（`Result`/`Span`/`Borrowed`/`Pair`）用 `clang++ -std=c++20 -ffreestanding -fno-exceptions -fno-rtti -fno-threadsafe-statics -Wall -Wextra -Werror -fsyntax-only` 在 host 与 `--target=riscv64-unknown-elf -march=rv64gc -mabi=lp64` 下**各过一遍**（片段本身不引用任何标准头）。
## 0. 结论摘要（六条）
1. **权利必须按对象类型索引**：`Cap<T, Generic, Specific>` 的 `Specific` 只能是 `T` 自己定义的权利集合类型（`T::Spec`）。若用**单一全局 `Right` 枚举**（设计参考 §1.1 的现状），`Cap<File, …, Frame::Map>` 就是类型合法的——正是 ADR-0006 §十 否决「单一层：纯全局位掩码」的理由（F3）。
2. **「不可伪造」在 C++ 里只能落实为三条**：类型系统（**不存在放大路径**：没有并集算子）+ **唯一构造入口**（`Cap<T,…>` 的私有构造只 friend `T::CapFactory`）+ **运行期终审**（`cap` 的槽位是权利的**唯一真相**，`Cap` 里的掩码只是快照）。代价与局限见 §6.3。
3. **`cap` 支持任意对象类型而不违反 S3.2 的办法是「代码泛型化 + 实例化点在所属模块」**：`cap` 的编译单元里只有模板与 `TypeOps` POD，不出现任何具体类型的引用；9 个类型的 `Spec`/`CapFactory`/`TypeDesc` 特化全写在各自模块的头文件里。
4. **能力空间是每进程一份的值对象**（`CapSpace`，槽位存储由调用方提供），不是全局静态表。这样 C2 途径 1（`fork` 复制能力空间）才可写，V3/V3b 才能在 L1 hosted 跑（S6.1）。设计参考 §1.2 的静态 `Table` 不成立（F6）。
5. **V3b 的来源槽位必须记「（空间, 索引, 代数）」三元组**，否则跨进程接收（途径 3）与槽位回收后无法正确回溯；建议再缓存「派生时刻父槽位的权利掩码」，使 C3 的父链审计在父槽位被回收后仍然成立（§6.1 / F8 / F14）。
6. **缺口：V13 要 `SCM_RIGHTS`，而 S5.3 的 syscall 清单里没有任何能承载控制消息的调用**（无 `sendmsg`/`recvmsg`）。内核侧完整，但**用户态没有到达它的门** → 须走 ADR（F9）。

---
## 1. 待完成内容
### 1.1 范围内

| # | 待完成内容 | 落点 | 服务的验收项 | 验证层 |
|---|---|---|---|---|
| 1 | 槽位表示、能力空间、按类型查找（**类型校验**，不是按名查找） | `cap` | V3 | L1 |
| 2 | 派生：**单调衰减 + 静默降级**（请求超权即降级，不报错） | `cap`（调 `lib` 的 `intersect`） | V3 | **L1（核心）** |
| 3 | 对象头 + 引用计数；释放最后一份即销毁（无 `Destroy` 权利） | `cap` | V3 | L1 |
| 4 | **来源槽位记录 + 父链回溯 + 权利单调性断言** | `cap` | **V3b** | L1 |
| 5 | 句柄代数（索引, 代数）：消灭陈旧句柄与槽位复用误判 | `cap` | V3 | L1 |
| 6 | `Cap<T,Generic,Specific>` 值类型、`SlotRef`、权利代数（只减不增） | `lib` | V3 | L1（`static_assert`） |
| 7 | 对象类型注册：`TypeDesc<T>`（编译期面）+ `TypeOps`（运行期面，POD 函数指针） | `lib` + 各所属模块 | V3、V7 | L1 + CI |
| 8 | 通用权利 `Duplicate` / `Transfer` 的确切语义与落点 | `cap` + `ipc` | V3、V7、V13 | L1 + L2 |
| 9 | 通道环缓冲（head/tail/capacity-mask）及其边界判定 | `ipc` 纯核心 | V7 | **L1（可穷举）** |
| 10 | 通道能力对 + **端点权力分离**（`Send`/`Recv` 是两种类型） | `ipc` | V7、V13 | L2 |
| 11 | 消息与能力的**原子**传递；缺 `Transfer` 时**整条消息不带能力** | `ipc` | V7、V13 | L2 |
| 12 | 阻塞/唤醒归属：`ipc` 只给条件与等待队列登记，睡眠由 `tcb`、选谁跑由 `sched` | `ipc`+`tcb`+`sched` | V7、V13 | L2 |
| 13 | `pipe` / `dup` / `dup2`；**fd = 能力表槽位索引**（C5） | `syscall`+`cap`+`ipc` | V13、V14 | L2 + L3 |
| 14 | C2 三条途径的接口形态（继承 / 派生 / 接收） | `proc`+`cap`+`ipc` | V10、V13 | 审查 + L2 |
| 15 | 引导时的能力创建与初始分配（谁能创建能力） | **未定，见 F1** | V0、V14 | 审查 |
| 16 | L1 测试集：`tests/hosted/cap/`（含 TypeId 唯一性）、`tests/hosted/ipc/` | 测试 | V3、V3b、V7 | L1 |
### 1.2 范围外（点明边界，不覆盖）

| 项 | 处置 | 依据 |
|---|---|---|
| RPC / `Channel::Call`、`GrantReply` | 推迟；`Channel` 只做非阻塞 `send`/`recv` | ADR-0006 §七 |
| 多接收者 / `Notification` | 推迟；`Channel` 只有一个 Recv 侧 | ADR-0006 §七 |
| `send-once` 权利 | 推迟 | ADR-0006 §七（对照 Mach `MACH_PORT_RIGHT_SEND_ONCE`，`evidence/mach/mach-port-rights.md` §1.6 [原文]） |
| 撤销（`Revoke`）/ 完整 CDT | 推迟；**但来源槽位字段要建**，否则 V3b 无法兑现 | S1.3、ADR-0006 §八 |
| `badge`（身份字段，不携带权力） | 推迟；**不预留占位字节**，理由见 §4.2 | ADR-0006 §七 |
| `Destroy` / `Enumerate` 权利、`Timer` 类型 | 推迟；释放最后一份即销毁；`nanosleep` 作用于当前执行体 | ADR-0006 §七 |
| SMP 下的能力表并发 | 范围外；锁归 S4.6（**C6：能力不解决数据竞争**） | S1.3、C6 |
| 硬件能力位（CHERI 类） | 范围外；本机**未找到一手来源** | S1.3 |

---
## 2. 对应接口（草案）
### 2.1 `lib`：权利代数 + `Cap` 值类型（纯核心 `src/lib/core_rights.cpp`）
**关键决定**：S3.2 的 `lib` 行全 ✗（不得依赖 `cap`），而 S3.1 又要求 `lib` 提供 `Cap` 的类型定义与权利集合运算。**解决办法：`lib` 只放"值"与"代数"，不放"表的操作"**（表操作是 `cap` 的成员函数，见 §2.2）。
```cpp
// include/kernel/lib/rights.h —— F2/F13：全部可在 static_assert 中求值
namespace kernel::lib {
using u8 = unsigned char; using u16 = unsigned short; using u32 = unsigned int;  // -nostdinc++
enum class Generic : u8 { Duplicate = 0, Transfer = 1 };            // R5 通用层，只有两位
struct GenericSet {                                  // 结构类型 NTTP：需要 defaulted ==
    u32 mask;
    constexpr GenericSet(u32 m) noexcept : mask(m) {}
    constexpr bool operator==(GenericSet const&) const noexcept = default;
    constexpr GenericSet intersect(GenericSet b) const noexcept { return GenericSet{ mask & b.mask }; }
};
constexpr GenericSet generic(Generic g) noexcept { return GenericSet{ 1u << unsigned(g) }; }
constexpr GenericSet GAll{ 3u }, GKeep{ 0xFFu };     // GKeep = 「不降权」哨兵（ADR-0006 §九.2）
static_assert(GKeep.intersect(GAll) == GAll);        // GKeep ∩ 任何 = 任何
// 专属权利集合：集合的类型由对象类型自己给出（T::Spec）。只有 intersect、没有 union
template <class Enum> struct RightsSet {
    u32 mask;
    explicit constexpr RightsSet(u32 m) noexcept : mask(m) {}          // 字面量（信任根/全权）
    constexpr RightsSet(Enum r) noexcept : mask(1u << unsigned(r)) {}  // 单元素，隐式允许
    constexpr bool operator==(RightsSet const&) const noexcept = default;
    constexpr RightsSet intersect(RightsSet b) const noexcept { return RightsSet{ mask & b.mask }; }
};
template <class T> constexpr bool subset_of(typename T::Spec a, typename T::Spec b) noexcept
{ return (a.mask & ~b.mask) == 0u; }                 // T 不可推导：调用处写 subset_of<T>(…)
}
```

```cpp
// include/kernel/lib/cap.h
namespace kernel::lib {
struct SlotRef { u32 space, slot, gen; };   // 只是"名字"：无对象指针、无权力（F10 / S3.3）
template <class T> class Ticket { friend struct T::CapFactory; constexpr Ticket() noexcept = default; };
template <class T, GenericSet G, typename T::Spec S>
class Cap {
public:
    Cap(Cap const&) = delete; Cap& operator=(Cap const&) = delete;   // 复制＝显式派生（§2.5）
    constexpr Cap(Cap&&) noexcept = default;
    [[nodiscard]] constexpr SlotRef ref() const noexcept { return ref_; }
    [[nodiscard]] constexpr typename T::Spec spec() const noexcept { return S.intersect(runtime_); }
    [[nodiscard]] constexpr GenericSet generic() const noexcept { return G.intersect(runtime_g_); }
    // 借用的收窄视图：不新建槽位、不增引用计数、不产生来源链（S3.7.5 只管"安装"）
    template <GenericSet G2, typename T::Spec S2>
    [[nodiscard]] constexpr Cap<T, G2, S2> narrow(Ticket<T>) const noexcept
        requires ((S2.mask & ~S.mask) == 0u) && ((G2.mask & ~G.mask) == 0u)
    { return Cap<T, G2, S2>{ ref_, runtime_, runtime_g_ }; }
private:
    template <class U, GenericSet GU, typename U::Spec SU> friend class Cap;  // 特化之间互构
    friend struct T::CapFactory;              // 唯一构造入口
    constexpr Cap(SlotRef r, typename T::Spec rt, GenericSet rg) noexcept : ref_(r), runtime_(rt), runtime_g_(rg) {}
    SlotRef ref_; typename T::Spec runtime_; GenericSet runtime_g_;
};
}
```

**要点**：① 没有 `operator|`，所以**从两个已持有的权利凑出更大的集合在语法上不存在**；能表达多权利集合的只有所属模块写下的**字面量**（如 `Frame::full()`），其使用点被 `static_assert` 封住。② `Cap` **不拥有槽位**（`lib` 不能调 `cap::release`）；所有权是 `cap::Handle`（§2.2）。③ `narrow` 产出**借用视图**，与 `dup`（新槽位）是两件事——这决定 V3b 的链上有什么。
### 2.2 `cap`：槽位、派生、来源链
纯核心 `src/cap/core_slot.cpp`（`constexpr`，F1/F2）：
```cpp
namespace kernel::cap {                     // 纯核心 src/cap/core_slot.cpp（constexpr，F1/F2）
using lib::u8; using lib::u16; using lib::u32; using lib::SlotRef;
struct Origin { u32 space, slot, gen; u8 kind; };                 // kind: Boot | Derive | Recv
struct SpecView { u32 mask; u16 type; };
enum class Audit : u8 { Ok, Broken, NotMonotone, BadType };
constexpr bool   handle_live(u32 slot_gen, SlotRef const& r) noexcept;    // 代数校验（D.3.3）
constexpr Origin record(Origin prev, u8 kind) noexcept;                   // 统一安装规则（S3.7.5）
constexpr u32    lowest_free(u32 word, u32 from) noexcept;                // fd：最低空闲（S5.4）
constexpr Audit  audit_step(SpecView child, SpecView parent) noexcept;    // V3b 的判定
}
```

```cpp
namespace kernel::cap {                     // 外壳 src/cap/space.cpp
using lib::Span; using lib::Result; using lib::SlotRef; using lib::Ticket; using lib::u16;
struct SlotMeta {                           // 一个槽位 = 一条能力表项
    u32 slot, gen, parent_mask;             // 索引 + 代数（D.3.3）+ 派生时父槽位掩码（§6.1）
    void* object; u32 mask, gmask; u16 type;  // 对象（只有 cap 与所属模块可见）+ 运行期权利（**唯一真相**）+ 类型 id
    Origin origin;                          // S3.7.5 / V3b
};
class CapSpace {                            // F4：单一命名的所有者，每进程一份（值对象）
public:
    static Result<CapSpace, Err> make(Span<SlotMeta> storage, u32 space_id) noexcept;
    template <class T>
    Result<SlotRef, Err> install(Ticket<T>, T* obj, typename T::Spec s, lib::GenericSet g) noexcept;
    Result<SlotRef, Err> derive(SlotRef src, u32 wanted, u32 g_wanted) noexcept;  // 静默降级
    Result<void, Err>    release(SlotRef r) noexcept;                            // 计数-1，归零即销毁
    Result<RawSlot, Err> resolve(SlotRef r, u16 want_type) noexcept;             // 类型校验 + 权利终审
    Result<Trace, Err>   trace(SlotRef r, unsigned depth) noexcept;              // 父链回溯（深度有界）
};
template <class T, lib::GenericSet G, typename T::Spec S>
class Handle {                              // RAII：析构即 release（只有 cap 能释放表项）
public:
    Handle(Handle const&) = delete; Handle(Handle&&) noexcept = default;  ~Handle() noexcept;
    // 先有 Cap 才能包成 Handle：本构造不授予任何权力；-nostdinc++ 下用 static_cast 而非 std::move
    Handle(CapSpace& cs, lib::Cap<T, G, S>&& c) noexcept;
    [[nodiscard]] lib::Cap<T, G, S> const& cap() const noexcept;
private:
    CapSpace* space_;                       // 与 F10 字面冲突，**未定**；备选：只存 space_id + 注册表
    lib::Cap<T, G, S> cap_;
};
}
```
### 2.3 对象类型注册：让 `cap` 支持任意类型而只依赖 `lib`
**运行期面**（`lib`，POD 函数指针，**不用虚函数** → 避开 F7/F8 与 `__cxa_pure_virtual`）：
```cpp
// include/kernel/lib/type_ops.h —— 运行期面：POD 函数指针，**不用虚函数**（避开 F7/F8）
namespace kernel::lib {
using TypeId = unsigned short;
struct TypeOps {                        // 只放"生命周期"，不放对象语义（S3.1）
    TypeId id; char const* name;        // name 供 V3b 打印派生链
    u32 full_mask;                      // 该类型的全权掩码
    void (*destroy)(void* obj) noexcept;
};
template <class T> struct TypeDesc;     // 主模板只声明；特化由**所属模块**提供
}
```

```cpp
// include/kernel/vm/frame.h —— vm 是 Frame 的所属模块（S3.4）
namespace kernel::vm {
class Frame {
public:
    enum class R : lib::u8 { Read = 0, Write, Execute, Map };
    using Spec = lib::RightsSet<R>;
    static constexpr Spec full()      noexcept { return Spec{ 0x0Fu }; }   // 唯一的多权利字面量
    static constexpr Spec read_only() noexcept { return Spec{ R::Read }; }
    static void destroy(void* obj) noexcept;
    struct CapFactory;                    // 只有它（及其 friends）能构造 Cap<Frame,…>
};
static_assert(Frame::full().mask == (1u << 4) - 1u);                  // F13
} // namespace kernel::vm
namespace kernel::lib {                   // 特化必须写在主模板所在命名空间（lib）
template <> struct TypeDesc<kernel::vm::Frame> {
    static constexpr TypeOps ops{ TypeId{ 1 }, "Frame", 0x0Fu, &kernel::vm::Frame::destroy };
};
}
namespace kernel::vm {
struct Frame::CapFactory {                // ① cap 分配表项 ② 本工厂定类型（S3.4 的两层）
    static lib::Result<cap::Handle<Frame, lib::GAll, Frame::full()>, Err>
    make(cap::CapSpace& cs, Frame* obj) noexcept;
    template <lib::GenericSet G, Frame::Spec S>
        requires ((S.mask & ~Frame::full().mask) == 0u)     // 封住字面量越界：S ⊆ full()
    static lib::Result<lib::Borrowed<lib::Cap<Frame, G, S>>, Err>
    borrow(cap::CapSpace& cs, lib::SlotRef r) noexcept;     // 终审在 cap::resolve（§6.2 第三层）
};
static_assert(sizeof(lib::Cap<Frame, lib::GAll, Frame::full()>) <= 32);
}
```
**S3.2 如何不被违反**：上两段代码**只在 `vm` 的翻译单元里被实例化**；`cap` 的实现文件里只有模板参数 `T` 与 `lib::TypeOps`，没有 `vm::`/`fs::` 符号，所以 `cap` 的依赖仍是「`lib` ✓，其余 ✗」——与 ADR-0004 的口径一致（矩阵管**编译期引用**）。
**代价**：`TypeId` 唯一性 `cap` 自己无法枚举（它不认识这些类型），只能由一个**包含全部类型头的 L1 测试**断言（§1.1 第 16 项）。
### 2.4 `ipc`：环缓冲、端点分离、能力传递
纯核心 `src/ipc/core_ring.cpp`：
```cpp
namespace kernel::ipc {                     // 纯核心 src/ipc/core_ring.cpp
using lib::u8; using lib::u32;
struct Ring { u32 head, tail, cap_mask; };                  // 容量为 2 的幂
constexpr u32  MaxCapsPerMessage = 8;                       // F13：上限编译期可见
static_assert(MaxCapsPerMessage <= 32);
constexpr bool empty(Ring const& r) noexcept;               constexpr bool full(Ring const& r) noexcept;
constexpr u32  readable(Ring const& r) noexcept;            constexpr u32  writable(Ring const& r) noexcept;
constexpr u32  advance(Ring const& r, u32 i) noexcept;
constexpr bool caps_passable(lib::GenericSet g) noexcept;   // 每份被传能力都要 Transfer
constexpr bool fits(Ring const& r, u32 bytes, u32 caps) noexcept;
}
```

```cpp
namespace kernel::ipc {                     // 外壳 src/ipc/channel.cpp
using lib::u8; using lib::u32;
class Channel {                             // 单向：一个环 + 一个发送侧标签
public:
    enum class R : lib::u8 { Send = 0, Recv };
    using Spec = lib::RightsSet<R>;
    static constexpr Spec send_only() noexcept { return Spec{ R::Send }; }
    static constexpr Spec recv_only() noexcept { return Spec{ R::Recv }; }
    static constexpr Spec full()      noexcept { return Spec{ 0x03u }; }
    struct CapFactory;
private:
    Ring ring_;
};
// pipe 的内核侧：**同一个 Channel 对象的两个能力**（方向由对象本身决定，§5.2 F7）
lib::Result<lib::Pair<cap::Handle<Channel, lib::GAll, Channel::send_only()>,
                      cap::Handle<Channel, lib::GAll, Channel::recv_only()>>, Err> create() noexcept;
struct SendOutcome { u32 bytes, caps_sent, caps_dropped; };   // 缺 Transfer 时 caps_dropped > 0
struct RecvOutcome { u32 bytes, caps; };
lib::Result<SendOutcome, Err> send(lib::Cap<Channel, lib::GAll, Channel::send_only()> const& ch,
                                  lib::Span<u8 const> bytes, lib::Span<lib::SlotRef const> caps) noexcept;
lib::Result<RecvOutcome, Err> recv(lib::Cap<Channel, lib::GAll, Channel::recv_only()> const& ch,
                                  lib::Span<u8> out, lib::Span<lib::SlotRef> caps_out) noexcept;
// 阻塞协议：ipc 不睡眠（S3.2：ipc ✗ sched）。登记与"最后一试"必须同一临界区，否则丢唤醒
lib::Result<SendOutcome, Err> send_or_register(lib::Cap<Channel, lib::GAll, Channel::send_only()> const& ch,
                                              lib::Span<u8 const> bytes,
                                              lib::Span<lib::SlotRef const> caps, tcb::Waiter& w) noexcept;
}
```
**能力传递的三条规则**（ADR-0006 决定 3 + S3.7.4 静默降级 + seL4 一手证据）：

1. **闸门在被传的那份能力上**：`caps` 每份都要 `Transfer`；缺任何一份 → **整条消息不带能力**，字节照传。seL4 是"降级为纯数据"（手册 §4.2.2 原文："…will result in a transfer of the raw message, without any capability transfer." [`evidence/sel4/seL4-manual.txt`，原文]），但它的闸门在**发送所用的 endpoint 能力**的 `Grant` 上（同 §3.1.4、Table 3.1）——本项目采纳更细的 Zircon 式（`Transfer` 在**被传的那份能力**上）。
2. **接收方声明的类型与权利是上界**：入站能力若权利更宽 → **静默降级**到接收方声明的集合。这条让 S3.7.4 的静默降级**第一次有了实际用途**，把 S3.7.4 与 C2 途径 3 扣在一起。
3. **原子**：字节与能力同进同出。失败路径必须先分配接收侧槽位、再出队，否则会出现"字节已交付、能力丢失"的中间态。
### 2.5 `syscall` 落点：`pipe` / `dup` / `dup2` / fd
**决定：fd 与能力表是"一张表"**——fd 就是槽位索引；能力空间分两段：`[0, FdLimit)` 为 fd 窗口（最低空闲优先，`close` 后代数 +1），`[FdLimit, N)` 为固定命名槽位（根目录、cwd、自身 `Process`）。理由：C5 要求 fd 是"能力的整数别名"、S5.4 要求"不是全局表的索引"；一张表使 `dup`/`close` 退化为纯槽位操作，权利只有一处真相。备选方案与代价见 F17。

| syscall | 所需权利（专属层 / 通用层） | 落点 |
|---|---|---|
| `pipe(fd[2])` | 无（创建通道不构成对既有对象的权力） | `ipc::create` + `cap` 安装两个槽位 |
| `dup(fd)` | `Duplicate`（S5.4：计数 +1，**不产生新权力**） | `cap::derive(fd, 同掩码)`，`origin = 源槽位` |
| `dup2(old,new)` | `old` 上 `Duplicate` | 先原子释放 `new`，再按 `dup` 安装 |
| `close(fd)` | 无（ADR-0006 推迟 `Destroy`：释放最后一份即销毁） | `cap::release` |
| `read`/`write` | **按 fd 背后的对象类型**：`File::Read` / `Channel::Recv` / `CharDevice::Read`… | 见 F13 |

**`read`/`write`/`lseek`/`close`/`ioctl`/`getdents64`/`fstat` 是 fd 多态的**：其权利要求取决于运行期才知道的对象类型，因此**不能**用"每个 syscall 一个编译期权利掩码"表达（设计参考 §7.1 与附录 E.12 的表对路径类调用成立，对 fd 类不成立）→ F13 给出两张表的分工。
### 2.6 阻塞与唤醒的模块归属

**条件**（环空/环满）在 `ipc`，纯核心可穷举；**等待队列与执行体状态**在 `tcb`（`Blocked`、`Waiter` 登记/唤醒；`ipc ✓ tcb`）；**选谁跑**在 `sched`（`sched ✓ tcb`，`ipc` 不依赖 `sched`）；**睡眠时机**在 `syscall`（只有它 ✓ `sched`：`send`/`recv` 返回 `WouldBlock` 后由它驱动重试）。**丢唤醒防线**：「最后一试」与「登记等待」必须在同一临界区（S4.6：睡眠时不得持有自旋锁 → 拷出/拷入在锁内，睡眠在锁外）。
## 3. 完备性论证
### 3.1 对照 S5.3 的每一个 syscall

| syscall | 本子系统的义务 | 覆盖 |
|---|---|---|
| `read` `write` | fd → 槽位 → 类型校验 → 该类型的 `Read`/`Write` | ✅ §2.5 + F13 |
| `open` `openat` | 路径 = 能力图**逐段派生**（每段 `Lookup`，静默降级） | ✅ 途径 2 |
| `close` `lseek` | 槽位释放、计数归零即销毁对象（§2.5）；`File::Seek` | ✅ |
| `brk` `mmap` `munmap` | 不属本子系统；但 `mmap` 必须传 `Cap<Frame>`，不得传物理地址 | 由 `vm` 负责 |
| `fork` | **途径 1**：子能力空间 = 父空间的**子集副本** | ✅ §6.1 |
| `execve` | **未定**：默认应**保留**能力空间（否则 busybox 的 exec 路径失去 fd）→ F11 | ⚠ 未定 |
| `wait4` | `Process::Wait`（另一进程的槽位能力，不是 tid） | ✅ |
| `exit` | 释放本进程全部槽位（`cap::teardown`） | ✅ |
| `getpid` `getppid` | 无能力需求；**pid 存在不等于按身份授权**（C1 只禁后者） | ✅ |
| `pipe` `dup` `dup2` | §2.5；`dup2` 需 `Duplicate` | ✅ |
| `getcwd` `chdir` | cwd 是一个命名槽位；`chdir` 需目标目录的 `Lookup` | ✅ |
| `mkdir` `unlink` | `Dir::Create` / `Dir::Unlink` + 前置 `Dir::Lookup`（S3.7.4） | ✅ 前置检查在 `syscall` |
| `getdents64` | `Dir::Read`；返回数据**不返回能力** | ✅ |
| `newfstatat` `fstat` | `Dir::Lookup` / `File::GetAttr`；`st_mode` 由持有权利**合成**（D.2 冲突 1） | ✅ |
| `ioctl` | 只允许按 `CharDevice`/`BlockDevice` 操作分权的必要项，不得是万能口子（D.1） | ⚠ 待枚举 |
| `kill` | `Process::Signal`；**不存在"枚举 tid 就能 kill"** | ✅ |
| `clock_gettime` `nanosleep` `rt_sigaction` `rt_sigprocmask` | 作用于当前执行体或时钟，无能力需求（`Timer` 类型已推迟） | ✅ |
| 范围外 syscall | 一律 `ENOSYS`；`is_known` 一张 `constexpr` 表判定 | ✅ |
| **`SCM_RIGHTS`** | **S5.3 无承载接口**（无 `sendmsg`/`recvmsg`） | ❌ **F9** |
### 3.2 对照 V0–V14

| 验收项 | 本子系统的贡献 | 判定 |
|---|---|---|
| V0 构建与启动 / V1 内核控制台 / V5 异常与中断 | 无（只需 `cap` 不引 `vm` 的分配器即可编进核） | — |
| V2 物理内存 | `Frame` 的对象头与引用计数由 `cap` 提供 | 依赖 |
| **V3 能力表** | 创建/派生/衰减/释放 + **L1 C3 断言**（对随机集合派生，断言结果 ⊆ 源） | ✅ 核心 |
| **V3b 来源链** | 来源槽位 + 父链回溯 + **权利单调性断言** | ✅ 核心 |
| V4 虚拟内存 | `Cap<AddressSpace>`（无权利，R6）、`Frame::Map` 的前置关系 | 依赖 |
| V6 执行体与调度 | `Thread` 无权利（S3.7.3）；等待队列在 `tcb` | 依赖 |
| **V7 通道** | 环缓冲、端点分离、消息与能力原子传递 | ✅ 核心 |
| V8 用户态 | fd = 槽位索引；`syscall` 是唯一入口 | 依赖 |
| V9 内存系统调用 | 本子系统只提供 `Frame` 能力的派生与释放 | 依赖 |
| V10 进程 | **途径 1**：`fork` 子空间 ⊆ 父空间 | 依赖 |
| V11 文件系统 | `Dir`/`File` 六权利、路径逐段衰减、`st_mode` 合成 | 依赖 |
| V12 块设备 | `BlockDevice` 两权利；DMA 用 `Cap<Frame>` | 依赖 |
| **V13 管道与信号** | `pipe`、`dup/dup2`、能力传递（内核侧完整）；**用户态缺门（F9）** | ⚠ 有缺口 |
| V14 最终验收 | 默认 `fork` ceiling 必须含 `Duplicate`，否则 `sh` 重定向失败（§6.1） | ⚠ 有前提 |

---
## 4. 可扩展性分析
### 4.1 该留扩展点（留点，但不实现）

1. **来源槽位 → CDT → 撤销，且槽位结构可加字段**：字段已在（`Origin` + `parent_mask`），加 `CapId`、`badge`、审计时间戳都只改 `SlotMeta` 一处。加撤销时改动仍集中在 `cap`（ADR-0006 §8.3 的三条理由，其中"内核状态每次启动重建"意味着没有历史数据迁移成本）。**留的是"派生化集中在一处"，不是"预留字节"**；**不留占位字段**（见 4.2.1）。
2. **`SlotRef` 里的 `space` 字段**：现在只表示"这个名字属于哪个能力空间"。将来做 **seL4 CNode 式层级能力空间**（`guard`/`guardSize` 是 CNode 能力里的定长字段 [`evidence/sel4/shared_types-64.bf`，原文]）或 Genode 式每组件 64K 定长空间 [原文，`evidence/genode/capability_space.cc`] 时，解析仍只发生在 `cap` 内，`SlotRef` 形状不变。
3. **`Transfer` 的"移动 / 复制"区分**：现在只有复制（发送方保留），与 `SCM_RIGHTS` 一致。将来加 `MOVE` 只需在 `send` 的 `caps` 参数上加 per-cap 标志（先例：Mach `MACH_MSG_TYPE_MOVE_SEND` / `COPY_SEND` / `MOVE_RECEIVE` [原文，§6.4]）。
4. **`Channel` 与等待队列解耦**：加多接收者 / `Notification` 时，`Channel` 只留环与两个等待队列，选谁收是 `sched` 的策略（与"`tcb` 存状态、`sched` 定策略"同构）。

### 4.2 过早设计（明确不做）

1. **在 `Cap`/`SlotMeta` 里预留冗余**：缓存对象指针（省一次表查找）与 F10/S3.3 字面冲突；预留 `badge`/审计占位字节是纯浪费（4.1.1 已说明后加是局部改动）。且 v1 只追求正确性（S1.3）。
2. **能力空间的动态增长与分片锁**：v1 用调用方提供的定长 `Span<SlotMeta>`（Genode 定长空间是可比规模下的先例）；无锁读 / 分片锁属 SMP，范围外（S1.3）。
3. **对象级与槽位级两套引用计数、`Enumerate`/`GetAttr` 式内省权利、硬件能力位**：对象级计数足够（S3.1 已定"对象头 + 引用计数"）；Zircon 有 `ZX_RIGHT_ENUMERATE` 但 ADR-0006 已推迟；硬件能力位**未找到一手来源**且 S1.3 在范围外。
4. **把 `read`/`write` 做成 `TypeOps` 虚函数表**：策略用模板、运行期多态只用于能力接缝（F7）；对象操作分派属 `syscall` 的编译期表（F13）。

---
## 5. 与标准的符合性 + 发现的问题
### 5.1 符合性

| 条款 | 本方案如何满足 |
|---|---|
| C1 无环境权威 | 能力是唯一授权来源；`getpid` 存在但不参与授权 |
| C2 三途径穷尽 | `Cap` 的私有构造只 friend `T::CapFactory`；接收走 `cap` 的跨空间安装；不存在按名查找 |
| C3 单调衰减 | 没有并集算子；唯一组合子是 `intersect`；派生静默降级；父链审计（V3b）是运行期证人 |
| C4 类型（非约定） | `Specific` 按类型索引 + 唯一构造入口 + 运行期终审；**局限见 §6.3** |
| C5 POSIX 是视图 | fd = 槽位索引；能力空间分 fd 窗口与命名槽位；不存在第二处权限状态 |
| C6 能力不管并发 | 阻塞协议显式拆到 `tcb`/`sched`；睡眠不持锁 |
| S3.2 / S3.4 | `cap` 只依赖 `lib`；`ipc` 依赖 `lib/arch/cap/vm/tcb`；类型特化的**实例化点在所属模块**；表项只有 `cap` 能分配、能力只有所属模块能创建、跨类型派生必须走所属模块接口 |
| S4.1 / S4.3 / S4.5 / S4.7 | 片段只用模板/`constexpr`/`enum class`/`static_assert`（无异常、无 RTTI、无 STL、无函数内静态）；`CapSpace` 存储由调用方提供；失败一律 `Result<T,E>`；环算术、权利代数、父链判定全部可 `static_assert` |
| S5.4 / S6.3 | `dup` = 计数 +1、不产生新权力；fd 不是全局表索引；C3 有两条验证（L1 随机集合断言 + 父链审计） |
### 5.2 发现的问题（需 captain 决定或转 ADR）

| # | 问题 | 级 | 建议 |
|---|---|---|---|
| **F1** | 设计参考 §7 把入口写成 `boot` 模块（`src/boot/init_caps.cpp`），但 **S3.1 的模块清单与 S3.2 的矩阵里没有 `boot`**；而 S7.1 要求"所属模块必须是 S3.1 中的模块" | 高 | 初始能力分配放进 `syscall`（该行 ✓ 全部），或走 ADR 新增模块行 |
| **F2** | S3.1 把 `Cap` 与权利集合运算放在 `lib`，但 S3.2 的 `lib` 行全 ✗（不能依赖 `cap`），而查表/派生必须在 `cap` | 高 | 值+代数在 `lib`，表操作在 `cap`；`Cap` 不含对象指针、不释放槽位（§2.1） |
| **F3** | 设计参考 §1.1 用**单一全局 `Right` 枚举**，使 `Cap<File, …, Frame::Map>` 类型合法——正是 ADR-0006 §十 否决的形状 | 高 | 每对象类型各自定义 `R` 与 `Spec`（§2.3） |
| **F4** | 设计参考的 `attenuate(Rights)` 丢掉通用权利参数，与 R1 的 `Cap<T,Generic,Specific>` 不一致；若默认清空通用层，init 的根目录能力将失去 `Duplicate/Transfer`，`sh` 的 `dup2` 与 `fork` 继承在 V14 失败 | 高 | `attenuate<S2, G2>` 显式化，默认 `GKeep`（ADR-0006 §九.2 的哨兵） |
| **F5** | 设计参考 §1.1 称"`intersect` 是唯一组合子"，但 §7.2 用 `only(A) \| only(B)` 构造集合——字面自相矛盾 | 中 | 区分**集合字面量**（信任根/所属模块）与**能力代数**（只 `intersect`）；本方案直接不提供 `\|` |
| **F6** | 设计参考 §1.2 的 `Table` 是全局静态方法表；能力空间必须**每进程一份**（S5.4、D.1、C2 途径 1） | 高 | `CapSpace` 为值对象，存储由调用方提供（同 `vm` 的帧存储模式） |
| **F7** | 设计参考 §6.2 的 `create_pair()` 返回两个**同类型** `Cap<Channel>`：端点权力分离（D.1）没落到类型上；若 `Channel` 双向，`Send`/`Recv` 无法区分方向 | 中 | `Channel` 单向；`pipe` 的两端是**同一对象**的 Send / Recv 两个能力 |
| **F8** | 设计参考的 `origin(Raw_cap) → Slot_id` 只记索引：跨进程接收（途径 3）指向的是**别人的空间**，且槽位回收后会误判 | 高 | `Origin{space, slot, gen, kind}` + 派生时缓存父掩码（§6.1） |
| **F9** | **V13 要求 `SCM_RIGHTS`，S5.3 的 syscall 清单里没有任何能携带控制消息的调用**：内核接口有，用户态无门 | **阻断** | 走 ADR：加 `sendmsg`/`recvmsg`（或明确以 `ioctl` 必要项承载）；否则按 S6.5「未达标但决定接受 + ADR」降级 |
| **F10** | `fork` 继承与 `Transfer` 的关系未定（S3.7.4 只写了"子集"）；若继承需 `Transfer`，则必须保证创建时默认全权且 `attenuate` 默认保持通用层 | 中 | 建议：继承需 `Transfer`（"交给其他主体"的字面），并规定默认 ceiling = `GAll`（POSIX 兼容） |
| **F11** | 设计参考的 `exec(..., inherited)` 显式列出继承能力，可能破坏 busybox 的 `exec` 路径（fd 丢失） | 中 | 默认"保留全部"，显式收窄作为可选参数 |
| **F12** | 本机无 Zircon 的**权利语义**一手来源（`fuchsia.googlesource.com` 被阻断；`rights-bits-0.3.3.rs` 只有位值） | 低 | 位值标 `[原文]`，语义标"经 ADR-0006 转述 = 二手" |
| **F13** | fd 多态 syscall（`read`/`write`/`lseek`/`close`/`ioctl`/`getdents64`/`fstat`）的权利要求取决于运行期对象类型，**不能**用"每 syscall 一个编译期掩码"表达 | 高 | 两张表：① `rights_of(Syscall)` 用于路径类；② `required(TypeId, FdOp)` 用于 fd 类，并同时给出操作入口 |
| **F14** | V3b 的父链审计在**源槽位被回收后**无法继续（链断） | 中 | 缓存 `parent_mask`：链断也能断言 `自身 ⊆ 父`，审计因此**全称**而非尽力而为 |
| **F15** | `cap::Handle` 需要 `CapSpace*` 才能 RAII 释放，与 F10「裸指针不得跨越模块边界」字面冲突 | 低 | **未定**；备选是只存 `space_id`，由 `cap` 注册表解析（代价：多一张全局表） |
| **F16 / F17** | 本任务禁止改 README，而 README §五.4 要求新文档必须登记（否则视为不存在）；**F17**："fd 与能力表一张"是本次决定，代价是 `dup2` 目标须限制在 fd 窗口内、命名槽位被 `close` 后进程失去根目录 | 低 | 登记时机由 captain 定（本文件 `docs/research/v1-specs/05-ipc-cap.md`）；F17 在接口上写明即可，将来改成两段式索引不影响 `Cap`/`CapSpace` |

---
## 6. 专节：C2 三条途径的接口对照 + 「不可伪造」的 C++ 落实
### 6.1 C2 三条途径的接口对照表

| | 途径 1：父进程继承 | 途径 2：派生 | 途径 3：通道接收 | （3'：`SCM_RIGHTS`） |
|---|---|---|---|---|
| 由谁提供 | `proc` + `cap`（C2 表） | `cap`（原创部分） | `ipc` | `syscall` + `ipc` |
| 编译期闸门 | 子进程声明的能力集合类型 | `narrow`/`derive` 的 `requires`：`S2 ⊆ S` 且 `G2 ⊆ G`（**不存在放宽的语法**） | 接收方声明的 `T` 与 `S2` | 无（fd 是整数） |
| 运行期闸门 | `Process::Spawn` + 每份能力的 `Transfer`（F10）+ 子空间 ⊆ 父空间 | `cap::derive` 取交集 → **静默降级**（S3.7.4） | 强制的 `Recv` + 发送方每份能力的 `Transfer` + 类型 id 匹配 + 入站超出声明时静默降级 | 同途径 3 |
| 接口形态 | `proc::spawn(parent, as, ceil: GenericSet)` → `Result<Handle<Process,…>,Err>`；`fork` 默认 `ceil = GAll`（**必须**含 `Duplicate`，否则 `sh` 的 `dup2` 在 V14 失败） | `cs.derive(fd, wanted, g) → Result<SlotRef,Err>`（新槽位、计数 +1、记来源）；`Cap::narrow<G2,S2>()` 只产出**借用视图**，不安装、不进链 | `ipc::send(ch, bytes, caps) → {bytes, caps_sent, caps_dropped}`；`ipc::recv(ch, out, caps_out)`；随后由**所属模块**的 `CapFactory::borrow<G,S>` 定类型 | `sendmsg`/`recvmsg`，**当前 S5.3 无此调用（F9）** |
| 记来源槽位 | `origin = 父进程的同名槽位`（跨空间） | `origin = 源槽位`（同空间） | `origin = 发送方槽位`（跨空间） | 同途径 3 |
| 验收项 | V10（`fork`） | V3（C3 断言） | V7、V13 | V13 |

**唯一安装规则**（S3.7.5）在实现上就是一条：任何槽位写入都走 `cap::CapSpace` 的 `install` / `derive` / `receive` 三个入口，三个入口都写 `Origin`；引导创建是"无来源"的那一种。
### 6.2 「不可伪造」在 C++ 里怎么落实（三层）
1. **第一层 · 类型系统（无放大路径）**：`Specific` 由对象类型索引（跨类型混用是编译错误）；`RightsSet` 只有单元素构造与 `intersect`，**没有并集**；`narrow`/`borrow`/`attenuate` 用 `requires`/`static_assert` 强制 `S2 ⊆ S`、`S ⊆ full()`。因此"更大的权利"在合法代码里**写不出来**。
2. **第二层 · 唯一构造入口**：`Cap` 的构造函数私有，只 friend `T::CapFactory`（`lib` 不知道它是谁）；`CapFactory` 只有所属模块能定义。创建能力需要 `Ticket<T>`，它也只能由 `CapFactory` 造。**跨类型派生必须经过目标类型所属模块的接口**（S3.4），实现上表现为：`syscall` 自己造不出 `Cap<File,…>`，只能调 `fs` 提供的 `File::CapFactory::borrow`。
3. **第三层 · 运行期终审（表是唯一真相）**：`Cap` 里的掩码只是**快照**；每次真正操作对象前，`cap::resolve` 都要（a）校验 `(space, slot, gen)`（代数不符即 `BadHandle`），（b）校验 `type == TypeDesc<T>::ops.id`，（c）用**槽位里的**掩码做最终交集。所以即使有人绕过类型系统伪造了"看起来更宽"的 `Cap`，**它得到的权力仍然是槽位里的**。补充：跨空间安装（接收）**不接受调用方指定的类型 id**——类型 id 取自**源槽位**，因此"把一份 `Dir` 标成 `AddressSpace` 全权"在实现上不可达。
### 6.3 代价与局限（必须承认）

| 代价/局限 | 说明 |
|---|---|
| **宏内核没有隔离边界** | C6 已承认：单一地址空间、单一特权域，任何内核代码都能读写内核内存。所以 C4 的"不可伪造"只能意味着**"不存在能构造更宽权力的合法路径"**，不意味着"物理上不可能伪造"。**这是最根本的局限。** |
| **同构先例也靠纪律** | Genode 的 `Native_capability(Data*)` 构造函数是 **public**（注释 `\noapi`，"used internally"），跨类型转换是 `reinterpret_cap_cast`（内部用 `static_cast`）——一个生产级能力系统同样只能做到"命名转换 + 约定" [原文，`evidence/genode/native_capability.h`、`capability.h`]。 |
| **`reinterpret_cast` / `memcpy` 绕不过编译器** | 需在 CI 加一条与 S6.3 的 C1 源码扫描同级的规则：**能力相关代码里禁止对能力类型做 `reinterpret_cast`/`memcpy`**。 |
| **每次操作多一次表查找** | `Cap` 不缓存对象指针（§4.2.1），`read`/`write` 各多一次槽位解析。v1 只追求正确性（S1.3）。 |
| **`TypeId` 唯一性无法由 `cap` 自证** | 需要一个包含全部类型头的 L1 测试来断言（§2.3）。 |
| **来源链不是 CDT** | 只能回答"直接来源"；被回收的槽位只能给出 `Broken`（+ 用缓存的父掩码仍可审计权利单调性），真正的祖先枚举与撤销都不做（S1.3、ADR-0006 §八）。 |
| **fd 与槽位同表** | `dup2` 目标须限制在 fd 窗口内；命名槽位被 `close` 后进程失去根目录（允许，但接口要写明）。 |
### 6.4 外部事实的一手来源索引（全部 [原文] 级）

seL4：**静默降级**、`GrantReply` 是 `Grant` 的弱形式 → `evidence/sel4/seL4-manual.txt` §3.1.4；**缺 `Grant` 时"消息照传、能力全不带"** → 同 §4.2.2；**CDT 追踪派生关系** → 同 §2.4.1、§3.1.5；**badge** → 同 §4.2.1；**权利 4 位** → 同 §3.1.4 + `evidence/sel4/constants.h`（`seL4_CapRightsBits 4`）；**CNode 的 `guard`/`guardSize`** → `evidence/sel4/shared_types-64.bf`。
Zircon：`DUPLICATE = 1<<0`、`TRANSFER = 1<<1`、`SAME_RIGHTS = 1<<31`、`WAIT = 0<<14 "Coming Soon!"` → `evidence/zircon/rights-bits-0.3.3.rs`（**位值 [原文]；语义未找到一手来源**，`fuchsia.googlesource.com` 被阻断，仅经 ADR-0006 转述 = 二手）。
Capsicum：`cap_rights_limit` 放大即失败（`CAPFAIL_INCREASE`）、只有子集允许 → `evidence/capsicum/sys_capability.c:245`；`dup`/`dup2` 在 capability mode 下可用、**没有** "can duplicate" 权利 → `evidence/capsicum/syscalls.master:362,612`、`capsicum_h_15.1.txt`；`CAP_LOOKUP` 是 `MKDIRAT`/`UNLINKAT`/`RENAMEAT_*` 的前置 → `capsicum_h_15.1.txt:114,155`。
Mach：接收权只能 `MOVE_RECEIVE`、发送权可 `COPY_SEND`、send-once 用后自毁 → `evidence/mach/mach-port-rights.md` §1、§4（引 OSF `kernel_interface`）。
Genode：能力里**没有**权利位、能力空间每组件 64K 槽、`Capability_data` 带 `uint8_t` 引用计数、`Native_capability(Data*)` 是 `\noapi` 的 public 构造 → `evidence/genode/capability_data.h`、`capability_space.cc`、`native_capability.h`。
