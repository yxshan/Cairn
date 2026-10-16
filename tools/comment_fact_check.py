#!/usr/bin/env python3
"""注释整改的「事实保全」复核工具（M0-32，cmt-headers 的 A 区方法固化）。

归属：`lib`（构建脚本），见标准 S4.9 的迁移策略。

做法：对每个改动过的文件，从**基线（HEAD）版的注释**里抽出
「反引号标识符 + 全部数值字面量」，逐个检查是否仍出现在**新版注释**里；
把不再出现的列出来给人复核。

⚠️ 这是【复核辅助】，不是门禁。A 区实测：首轮 53 处告警里 14 处是真缺失
（其余是改写后语义等价、或换到代码里去了）⇒ 信噪比约 1:3，必须人看一眼再决定。

用法：python3 tools/comment_fact_check.py [路径前缀 ...]   （默认全库）
"""
from __future__ import annotations

import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TOKEN_RE = re.compile(r"`([^`\n]{2,60})`|(\b\d[\w.]*\b)")
COMMENT_LINE = re.compile(r"^\s*(//|/\*|\*)")


def comment_text(src: str) -> str:
    """只取注释行（含块注释体内的 * 行），拼成一段文本。"""
    return "\n".join(l for l in src.split("\n") if COMMENT_LINE.match(l))


def facts(src: str) -> set[str]:
    out: set[str] = set()
    for m in TOKEN_RE.finditer(comment_text(src)):
        tok = (m.group(1) or m.group(2) or "").strip()
        if tok:
            out.add(tok)
    return out


def main(argv: list[str]) -> int:
    paths = argv[1:] or ["src/", "include/", "user/", "test/", "verify/"]
    changed = subprocess.run(["git", "diff", "--name-only", "HEAD", "--", *paths],
                             cwd=ROOT, capture_output=True, text=True).stdout.split()
    if not changed:
        print("  没有相对 HEAD 的改动文件")
        return 0
    total = 0
    for rel in changed:
        if Path(rel).suffix not in (".cpp", ".hpp", ".h", ".S"):
            continue
        old = subprocess.run(["git", "show", f"HEAD:{rel}"], cwd=ROOT,
                             capture_output=True, text=True).stdout
        new = (ROOT / rel).read_text(encoding="utf-8")
        lost = sorted(f for f in facts(old) - facts(new))
        if lost:
            total += len(lost)
            print(f"  {rel}")
            for f in lost:
                print(f"      · {f}")
    print(f"\n  合计待复核 {total} 处（这是复核清单，不是失败计数；请逐条确认是"
          f"「改写后语义等价 / 挪到代码里」还是「真丢了事实」）")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
