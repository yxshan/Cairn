#!/usr/bin/env python3
"""门禁体检：对 test-l2 的全部 grep 门禁做绿 / 红双向体检。

用法：python3 tools/gate_audit.py [日志路径]        （默认 build/run.log）

两件事都必须过，否则退出码非 0：

  1. 绿：每一条门禁在给定日志上都要命中；
  2. 红：用同一个匹配器（grep；带 -E 的仍用 -E，避免 BRE 里 ( ) + 的字面语义被
     Python 正则误解）把匹配行删掉之后，该门禁必须不再命中 —— 说明它真的在判别那一行。

门禁来源是 Makefile 自己的 test-l2 配方（`make -n test-l2`），不是手抄的清单，
所以新增门禁会自动进入体检。

@see docs/v1/子代理-t15-修复说明.md
"""

import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

GATE_RE = re.compile(
    r"grep -q(E)? '((?:[^'\\]|\\.)*)' (?:build/run\.log|\$\(BUILD\)/run\.log)")


def gate_patterns() -> "list[tuple[bool, str]]":
    """从 test-l2 的展开配方里取出全部门禁的 (是否 -E, 模式)。"""
    out = subprocess.run(["make", "-n", "test-l2"], capture_output=True, text=True,
                         cwd=ROOT).stdout
    text = " ".join(l.strip() for l in out.splitlines() if l.startswith("\t"))
    return [(m.group(1) == "E", m.group(2)) for m in GATE_RE.finditer(text)]


def _tmp(data: str) -> str:
    with tempfile.NamedTemporaryFile("w", delete=False, suffix=".log") as f:
        f.write(data)
        return f.name


def hits(pattern: str, fixed: bool, data: str) -> bool:
    """在 data 上跑门禁的同一个匹配器。"""
    path = _tmp(data)
    try:
        args = ["grep", "-qE" if fixed else "-q", pattern, path]
        return subprocess.run(args, capture_output=True).returncode == 0
    finally:
        os.unlink(path)


def without(pattern: str, fixed: bool, data: str) -> str:
    """把匹配行删掉（与门禁同一个匹配器）。"""
    path = _tmp(data)
    try:
        args = ["grep", "-v"] + (["-E"] if fixed else []) + [pattern, path]
        return subprocess.run(args, capture_output=True).stdout.decode("utf-8", "replace")
    finally:
        os.unlink(path)


def main() -> int:
    log = Path(sys.argv[1]) if len(sys.argv) > 1 else Path("build/run.log")
    if not log.is_absolute():
        log = ROOT / log
    if not log.exists():
        print(f"✗ 日志不存在：{log}（先跑 make test 或 make test-l2）")
        return 2

    data = log.read_text(encoding="utf-8", errors="replace")
    pats = gate_patterns()
    if not pats:
        print("✗ 没有从 Makefile 的 test-l2 里解析出门禁 —— 配方格式变了？")
        return 2

    missing = [p for ok, p in pats if not hits(p, ok, data)]
    not_discriminating = [p for ok, p in pats if hits(p, ok, without(p, ok, data))]

    total = len(pats)
    print(f"日志 = {log}")
    print(f"门禁 = {total}")
    print(f"绿（在本日志上命中）     = {total - len(missing)}/{total}")
    print(f"红（删掉匹配行后不命中） = {total - len(not_discriminating)}/{total}")
    for p in missing:
        print(f"  （未命中）{p[:70]}")
    for p in not_discriminating:
        print(f"  （不具判别力）{p[:70]}")
    return 0 if (not missing and not not_discriminating) else 1


if __name__ == "__main__":
    sys.exit(main())
