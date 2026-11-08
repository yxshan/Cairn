#!/usr/bin/env python3
"""系统调用登记表的一致性门禁（G-A / G-B）。

@brief `syscall.hpp` 的编号、`syscall.cpp` 的分发表、`syscall_name()` 三者必须一致。
@resp 解析三处并交叉校验：
       G-A1 每个 `Nr_*` 必须有分发表的 `case Nr_*:`（防"加了编号没实现"）；
       G-A2 分发表的每个 `case Nr_*:` 必须有 `Nr_*` 定义（这一条编译期本来也会挡，
            留着是为了让本脚本单独跑时也能给出清楚的原因，而不是只看到编译错误）；
       G-A3 `Nr_*` 的**编号不得重复**（复制粘贴 bug，**能编译通过**、运行期静默走错分支）；
       G-A4 `syscall_name()` 里给某个**已实现**编号起的名字，必须与 `Nr_*` 的后缀一致
            （防编号与名字错配，同样能编译通过）。
@nonresp 不检查编号是否与 Linux UAPI 一致（那是 `docs/abi/riscv64-syscalls.tsv` 的职责），
         也不判断某个 syscall 的行为对不对。
@onfail 任一条不成立就逐条打印并返回非零；解析出 0 个编号时也失败（不静默通过）。
@note 为什么要这个：拆 `on_user_ecall` 会让"加 syscall 时漏登记"的机会变多。
      G-A3 与 G-A4 抓的是**能编译、能过现有全部门禁、却在运行期静默出错**的那两类。
"""
from __future__ import annotations

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
HPP = ROOT / "include/kernel/syscall/syscall.hpp"
CPP = ROOT / "src/syscall/syscall.cpp"


def main() -> int:
    hpp = HPP.read_text(encoding="utf-8")
    cpp = CPP.read_text(encoding="utf-8")

    pairs = re.findall(r"^inline constexpr lib::u64 (Nr_[a-z0-9_]+)\s*=\s*(\d+);", hpp, re.M)
    if not pairs:
        print("  ✗ G-A：在 syscall.hpp 里解析出 0 个 Nr_* —— 格式变了？")
        return 1
    nrs = {name: int(num) for name, num in pairs}

    dispatch = re.findall(r"^\s+case (Nr_[a-z0-9_]+):", cpp, re.M)
    if not dispatch:
        print("  ✗ G-A：在 syscall.cpp 里解析出 0 个 case Nr_* —— 分发表形状变了？")
        return 1
    dispatch_set = set(dispatch)

    # syscall_name 的函数体（从定义起到下一个顶层 } 之前，用长度上限截断即可）
    start = cpp.find("syscall_name(lib::u64 nr)")
    if start < 0:
        print("  ✗ G-A：找不到 syscall_name() 的定义")
        return 1
    body = cpp[start:start + 6000]
    names = {int(n): nm for n, nm in re.findall(r'case (\d+):\s*return "([^"]+)";', body)}

    failures: list[str] = []

    for name in sorted(set(nrs) - dispatch_set):
        failures.append(f"G-A1：{name} = {nrs[name]} 有编号但没有分发表的 case")
    for case in sorted(dispatch_set - set(nrs)):
        failures.append(f"G-A2：分发表有 case {case} 但没有对应定义")

    seen: dict[int, str] = {}
    for name, num in sorted(nrs.items(), key=lambda kv: kv[1]):
        if num in seen:
            failures.append(f"G-A3：编号 {num} 被 {seen[num]} 与 {name} 重复占用")
        else:
            seen[num] = name

    # 编号 -> Nr_ 名字 的反查表（nrs 是按名字做键的，别再拿编号去 in nrs —— 那永远 False）
    by_num = {num: name for name, num in nrs.items()}
    for num, nm in sorted(names.items()):
        if num in by_num:
            want_suffix = by_num[num][3:]  # 去掉 "Nr_" 前缀
            if nm != want_suffix:
                failures.append(
                    f"G-A4：编号 {num} 在 syscall_name 里叫 {nm}，但分发表里是 {want_suffix}")

    print(f"  -- G-A/G-B：{len(nrs)} 个编号 / {len(dispatch_set)} 个 case / "
          f"{len(names)} 个名字 --")
    if failures:
        for f in failures:
            print(f"     ✗ {f}")
        return 1
    print("     ✓ 四条全过（编号↔case 双向、编号不重复、已实现编号的名字与 Nr_ 后缀一致）")
    return 0


if __name__ == "__main__":
    sys.exit(main())
