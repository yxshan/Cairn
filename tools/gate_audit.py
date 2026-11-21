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

# 文件级说明（标签写在 # 注释里，与本仓库其余文件的约定一致）。
#
# @brief 门禁体检：对 test-l2 的全部 grep 门禁做绿 / 红双向体检。
# @resp   从 Makefile 的 test-l2 配方文本里取出全部门禁，逐条检查「在给定日志上命中」
#         与「删掉匹配行后不再命中」，并守住「体检不得改动 build/disk.img」这条边界。
# @nonresp 不产出日志（日志由 make test-l2 产出），不修门禁本身；
#         也不覆盖计数式、循环式、多趟持久化那几条判据 —— 它们不在删行式体检的能力内。
# @onfail 绿方向有未命中、红方向有不具判别力的门禁、或体检动了 disk.img 时返回非零退出码；
#         日志不存在或无从解析时返回 2。不重试、不静默放过。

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
    """从 Makefile 的 test-l2 配方**文本**里取出全部门禁的 (是否 -E, 模式)。

    这里刻意不跑 `make -n test-l2`：那条配方的首行含 `$(MAKE)`，`-n` 并不会阻止
    它执行，于是体检本身会把 `build/disk.img` 删掉并顺带破坏并发的 QEMU 测试。
    直接读文本没有副作用，也不需要构建产物。"""
    text = (ROOT / "Makefile").read_text(encoding="utf-8")
    return [(m.group(1) == "E", m.group(2)) for m in GATE_RE.finditer(text)]


def uncovered_gates() -> "list[tuple[int, str]]":
    """有 `✗`/`ok=0` 但那一条不是"读 run.log 的字面量 grep -q"的门禁（行号, 原文）。

    判据：该行本身或其上一个非空行里出现 `grep -q '<字面量>' ... run.log` 才算覆盖；
    用变量（`"$$want"`）或循环（`for n in ...`）的模式不吃文字匹配，所以列出来。"""
    lines = (ROOT / "Makefile").read_text(encoding="utf-8").splitlines()
    out: list[tuple[int, str]] = []
    for i, line in enumerate(lines):
        if "✗" not in line or "ok=0" not in line:
            continue
        cand = [line]
        j = i - 1
        while j >= 0 and not lines[j].strip():
            j -= 1
        if j >= 0:
            cand.append(lines[j])
        if not any(GATE_RE.search(c) for c in cand):
            out.append((i + 1, line.strip()))
    return out


def gate_total() -> int:
    """`test-l2` 配方里"会报 ✗"的判据总条数（含删行式体检覆盖不到的那些）。"""
    text = (ROOT / "Makefile").read_text(encoding="utf-8")
    return sum(1 for line in text.splitlines() if "✗" in line and "ok=0" in line)


def disk_fingerprint() -> "tuple[int, int] | None":
    """`build/disk.img` 的大小与 mtime（用作"体检不得动它"的判据）。"""
    f = ROOT / "build" / "disk.img"
    if not f.exists():
        return None
    st = f.stat()
    return (st.st_size, int(st.st_mtime))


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


def check_log_freshness() -> str | None:
    """门禁体检读的是 build/run.log。日志比内核旧就说明它来自上一趟启动 —— 那时
    §"删行式体检"会基于陈旧内容判绿或判红，两头都不可信（实测过一次 92/94）。
    所以这里直接拒绝：先跑 make test，再来体检。"""
    log = ROOT / "build/run.log"
    kern = ROOT / "build/kernel.bin"
    if not log.exists():
        return "build/run.log 不存在 —— 先跑 make test"
    if kern.exists() and log.stat().st_mtime < kern.stat().st_mtime:
        return ("build/run.log 比 build/kernel.bin 旧 —— 它是上一趟的日志，"
                "先跑 make test 再来体检")
    return None


def main() -> int:
    stale = check_log_freshness()
    if stale is not None:
        print(f"  x 体检拒绝执行：{stale}")
        return 2
    log = Path(sys.argv[1]) if len(sys.argv) > 1 else Path("build/run.log")
    if not log.is_absolute():
        log = ROOT / log
    if not log.exists():
        print(f"✗ 日志不存在：{log}（先跑 make test 或 make test-l2）")
        return 2

    data = log.read_text(encoding="utf-8", errors="replace")
    disk_before = disk_fingerprint()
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

    # 覆盖边界：删行式红方向只对"读 build/run.log 的 grep -q"这一类成立。
    # 计数式、`[ $$ok -eq 1 ]` 式、MiB 循环式的那几条原理上不在这套体检里 ——
    # 列为边界而不是假装它们被覆盖了。
    all_gates = gate_total()
    # 把"哪几处不在体检内"逐条列出来 —— 只说"有 7 处"等于让人自己去找，
    # 而找不到的那几处正是最容易被当成"已被覆盖"的。
    uncov = uncovered_gates()
    if uncov:
        print(f"        不在删除式体检内的 {len(uncov)} 处（逐条）：")
        for ln, txt in uncov:
            print(f"          Makefile:{ln}  {txt[:96]}")
    auditable = all_gates - len(uncov)
    print(f"覆盖边界：test-l2 配方共 {all_gates} 条判据；{len(uncov)} 条原理上不吃删行式审计"
          f"（上面逐条列出：变量模式 / 计数式 / 循环式 / 多趟持久化）；"
          f"其余 {auditable} 条里共有 {total} 个不同的 grep 模式（有一行含两个模式）。")
    print("注意：本体检的红方向看不见"
          "『标记也印在失败信息里』这一类缺陷"
          "（删掉匹配行后门禁仍会命中），这类门禁必须另做机制变异。")

    for p in missing:
        print(f"  （未命中）{p[:70]}")
    for p in not_discriminating:
        print(f"  （不具判别力）{p[:70]}")

    # 体检自己不得动 build/disk.img —— 并发的 QEMU 测试不该被它破坏（参见 F4 的判据）。
    disk_after = disk_fingerprint()
    if disk_before != disk_after:
        print(f"✗ 体检动了 build/disk.img：{disk_before} -> {disk_after}")
        return 1
    if disk_before is not None:
        print(f"build/disk.img 未被改动（size={disk_before[0]}）")

    return 0 if (not missing and not not_discriminating) else 1


if __name__ == "__main__":
    sys.exit(main())
