# ADR-0010：`Cap` 与 `Handle` 的表示形态

> 状态：**已接受**
> 日期：2026-10-12
> 影响条款：标准 **S3.7.2 / S3.7.3 / S3.7.6 R1**（措辞收敛）、**附录 E.2 / E.12**（重写样例）
> 标准版本：v2.7 → v2.8
> 依据：[00-汇总与缺口检查.md](../research/v1-specs/00-汇总与缺口检查.md) 的 **X1 / X2 / X13 / X20**；**本轮实测**

---

## 背景

六份子系统调研各自写了一份 `Cap` 的接口草案，t7 对账后列出 **X1**：至少四种互不相容的写法，影响**全部跨模块签名**，且 S7.5 冻结后改动需 ADR + 全量回归。

本 ADR 把它定死。**这不是风格问题**——它是整批决策的地基：`Cap` 形态不定，`fs`/`dev`/`ipc`/`proc` 的接口签名一个字都写不出来。

---

## 一、实测证据（本轮，非转述）

用 S4.1 的全套旗标 + `-std=c++20`，host 与 `riscv64-unknown-elf` 双目标：

| 候选写法 | 结果 |
|---|---|
| **第三参 = 值**：`template <class T, lib::GenericSet G = lib::GAll, auto S = T::full()>` | **✓ 通过**。四条 `static_assert` 全过：`Cap<File>`（单参=全权）、显式衰减、`permits` 判定、通用层携带 |
| 第三参声明带 `typename`（`05 §2.1` 的形态） | **✓ 通过**——clang 22 **接受**该声明且 `S` 表现为**值** |
| **第三参 = 类型**（`01-vm` 现用的 `Cap<Frame, lib::GAll, Frame::Spec>`） | **✗ 编译失败**：`template argument for non-type template parameter must be an expression` |

### 对 t7 的 X1 的一处更正

t7 判「`05 §2.1` 自身内部即不一致（声明为类型形参却当值用）」。**实测不成立**——该声明编译通过，且 `S` 就是值。

**真正的不相容只有一处**：`01-vm` 把**类型**（`Frame::Spec`）当**值**传给第三参。这一处实测编译失败。

> 这正是「把文档里的代码当代码编译」这条纪律的价值：**它把一个被三家转述为"三说互不相容"的问题，收敛成一处的具体编译错误。**

---

## 二、决策

### 2.1 `Cap` 的形态：`Cap<T, G, S>`，后两参有默认值

```cpp
// lib：值 + 代数（S3.1 已如此规定）
namespace kernel::lib {
enum class Generic : uint8_t { Duplicate = 1, Transfer = 2 };
struct GenericSet { uint8_t mask; };
constexpr GenericSet GAll{ 0x3 };
}

// 每个对象类型各自定义 Spec（structural type ⇒ 可作 NTTP）
namespace kernel::fs {
struct File {
    enum class R : uint16_t { Read=1, Write=2, Seek=4, Truncate=8, GetAttr=16, Execute=32 };
    struct Spec { uint16_t mask; };
    static constexpr Spec full() noexcept;
    static constexpr Spec only(R) noexcept;
    static constexpr Spec intersect(Spec, Spec) noexcept;
    static constexpr bool permits(Spec, R) noexcept;
};
}

template <class T, lib::GenericSet G = lib::GAll, auto S = T::full()>
class Cap {
public:
    T*               object() const noexcept;
    constexpr typename T::Spec spec() const noexcept { return S; }   // 编译期常量
    constexpr bool   permits(typename T::R r) const noexcept { return T::permits(S, r); }
private:
    friend class Table;          // 唯一构造入口（C4）
    Slot_id slot_;
};
```

**三条要点：**

| # | 决策 | 理由 |
|---|---|---|
| 1 | **第三参必须是值（NTTP），不能是类型** | 只有值能区分 `Read` 与 `Write`；传类型实测编译失败 |
| 2 | **后两参必须带默认值** | 使 `Cap<File>` 成为合法简写 ⇒ `03`/`04`/`05 §2.4` 的单参用法**无需改动** |
| 3 | **不采用 `typename T::Spec S` 形态** | clang 22 接受，但标准措辞不明确、可能不可移植。统一写 `auto S`（或裸 `T::Spec S`），**消除歧义** |

### 2.2 `Handle` 用单参 `Handle<T>`

**权利的唯一真相是槽位**（`05 §0`：槽位是权利唯一真相）。句柄只是槽位引用 ⇒ **句柄不得携带权利参数**。

- `02 §2.7` 的 `Handle<Process>`（1 参）**正确**
- `01`/`05` 的 `Handle<T, G, S>`（3 参）**错误**，须改
- syscall 边界上只有裸整数（S5.4：fd 是能力的整数别名）

### 2.3 权利代数归 `lib`（修正 X2）

标准 **S3.1 的 `lib` 行原文**已规定：

> `lib` | 无依赖工具：`Result<T,E>`、`Span<T>`、`Bitmap`、`IntrusiveList`、`kprintf`、**`Cap<T,Rights>` 的类型定义与 `Rights` 集合运算** | …不依赖任何其他模块

**所以代数必须在 `lib`**，`cap` 只拥有**表操作**（槽位、派生、引用计数、来源）。
`03 §2.1` 把 `Rights_of` 放 `kernel::cap` 会迫使 `lib::Cap` 依赖 `cap`，**直接违反 S3.2 的 `lib` 行全 ✗**。→ `03` 的归属须改。

### 2.4 无权利类型（修正 X13）

`AddressSpace` 与 `Thread` 无权利（S3.7.3）。补充规定：

> 无权利类型的 `Spec` 是**零掩码单值类型**，`full() == {}`，`permits` **恒真**，`intersect` 返回自身。`Cap<T>` 与 `Cap<T, G>` 都可写，但 `S` 只有一个合法值。

写进 **S3.7.3**。

### 2.5 重写标准附录 E.2 / E.12 与设计参考 §7.2（修正 X20）

标准**自己的**附录 E.2 / E.12 仍在用**单一全局 `enum class Right`** 与 `only(A) | only(B)`，即 ADR-0006 §十已否决的形状；`设计参考` §7.2 同。

> **队长先前的"作废"标注只覆盖了 `设计参考` 第 1 章，是漏的。** 本 ADR 一并覆盖：附录 E.2/E.12 改写为**每类型各自 `Spec`**、**不提供 `operator|`**（集合字面量用 `T::only(...)` / `T::intersect(...)` 构造）。

---

## 三、后果

**好的**

- 全部跨模块签名**可以开始写**——这是解除了接口层的硬阻塞
- 单参 `Cap<T>` 简写成立 ⇒ 三份调研（03/04/05）的既有用法**零改动**
- 编译期衰减 + `Cap<T>` 简写**同时**成立，C4 与易用性不再对立
- 把 X1 从"四说互不相容"收敛成"一处编译错误"

**坏的**

- `01-vm` 的所有 `Cap<Frame, lib::GAll, Frame::Spec>` **必须逐处改**（约 3 处）
- `01`/`05` 的 `Handle<T,G,S>` 须改为 `Handle<T>`
- `03 §2.1` 的权利代数归属须从 `cap` 移到 `lib`
- 无权利类型需要一层"退化的 `Spec`"样板

**需要后续补的**

- 标准 v2.8：S3.7.2/S3.7.3/S3.7.6 R1 措辞收敛 + 附录 E.2/E.12 重写
- `设计参考` §1、§7.2 须重写（该文件级别 3，从属于本标准）

---

## 四、被否决的方案

| 方案 | 否决理由 |
|---|---|
| **第三参传类型**（`01-vm` 的 `Cap<Frame, G, Frame::Spec>`） | **实测编译失败** |
| 权利纯**运行期**掩码（`04-P3` 的建议） | 削弱 C4；且标准 **S5.1 明文**要求"衰减以**类型转换**表达，转换函数必须能在编译期确定结果权限集合" |
| 单一**全局** `enum class Right` | ADR-0006 §十已否决：它使 `Cap<File, …, Frame::Map>` 类型合法，破坏 C4 |
| `Handle<T,G,S>`（带权利） | 权利的唯一真相是槽位（`05 §0`）；句柄携带权利会产生"句柄里的权利"与"槽位里的权利"两个真相 |
| 强制三参、**不给默认值** | 会使每一处签名都要写全参数，且 `03`/`04`/`05` 的既有单参用法全部作废——收益为零 |

---

## 五、决议

```
决议人：提问者（授权按 captain 建议执行）    日期：2026-10-12
决定：接受
```

**接受的先决条件**：无。**标准修订随 v2.8 落地。**
