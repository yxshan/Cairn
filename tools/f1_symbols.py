#!/usr/bin/env python3
"""F1 的符号级检查（S6.7 门禁表里的 F1）。

@brief 纯核心的目标文件里不得出现对 arch:: / dev:: 的【未解析引用】。
@resp 对本仓库 build/ 下所有 core_*.cpp.o 跑 `nm -u -C`，把 arch:: / dev:: 的引用
       列出来（constexpr 白名单除外）；有一条就失败。
@nonresp 不做 AST 分析，也不检查"头文件里声明了但没人调用"的情况。
@onfail 打印逐条引用并返回非零；找不到任何 core 目标文件时也失败（不静默通过）。
@note 为什么比词法扫描强：`using arch::read_time;` 之后再写 `read_time()`，
       源码里看不到 arch:: 前缀，词法门禁会漏；但符号表里那条未解析引用跑不掉。
       模板实例化与"取地址后再调用"同理。
       仍然抓不到的：通过函数指针变量调用（重定位指向变量而不是函数）。
"""
from __future__ import annotations

import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
NM_CANDIDATES = ("riscv64-elf-nm", "llvm-nm", "nm")

# constexpr 白名单：纯核心允许调用这些（它们没有效果，编译期求值）。
ALLOW = re.compile(r"\b(Pte|pte_is_|make_\w*_pte|pte_pa)")


def find_nm() -> str | None:
    for name in NM_CANDIDATES:
        found = subprocess.run(["sh", "-c", f"command -v {name}"], capture_output=True, text=True)
        if found.returncode == 0 and found.stdout.strip():
            return found.stdout.strip()
    return None


def main() -> int:
    sources = sorted(p.relative_to(ROOT).as_posix() for p in ROOT.glob("src/*/core_*.cpp"))
    objects = sorted(ROOT.glob("build/*/core_*.cpp.o"))
    if not sources:
        print("  ✗ F1（符号级）：src/*/core_*.cpp 一个都没找到 —— 目录结构变了？")
        return 1
    # 集合必须一一对应：少了对象说明那个 TU 没编过（编译失败时对象会缺席），
    # 这时只检查剩下的几个就等于"少检查了却悄悄通过"。
    if len(objects) != len(sources):
        print(f"  ✗ F1（符号级）：源码 {len(sources)} 个 core TU，但只有 {len(objects)} 个目标文件"
              f" —— 有一个没编过？先 make 成功再跑本检查")
        return 1
    nm = find_nm()
    if nm is None:
        print("  ✗ F1（符号级）：找不到 nm（试过 riscv64-elf-nm / llvm-nm / nm）")
        return 1

    out = subprocess.run([nm, "-C", "-u", *[str(o) for o in objects]],
                         capture_output=True, text=True)
    if out.returncode != 0:
        print(f"  ✗ F1（符号级）：nm 失败：{out.stderr.strip()[:200]}")
        return 1

    bad: list[str] = []
    for line in out.stdout.splitlines():
        line = line.strip()
        m = re.match(r"^[0-9a-fA-F]*\s*U\s+(.+)$", line)
        if not m:
            continue
        sym = m.group(1).strip()
        # 注意：nm -C 给的是完整限定名（kernel::arch::read_time），
        #   所以不能判 startswith("arch::") —— 那样永远匹配不上（踩过）。
        if not (re.search(r"(?:^|::)arch::", sym) or re.search(r"(?:^|::)dev::", sym)):
            continue
        if ALLOW.search(sym):
            continue
        bad.append(sym)

    print(f"  -- F1（符号级）：{len(objects)} 个纯核心目标文件里不得有 arch::/dev:: 的未解析引用 --")
    if bad:
        for sym in bad:
            print(f"     ✗ {sym}")
        return 1
    print("     ✓ 0 条（含 using 别名、模板实例、取地址后再调用）")
    return 0


if __name__ == "__main__":
    sys.exit(main())
