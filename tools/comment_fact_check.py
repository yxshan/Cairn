#!/usr/bin/env python3
"""注释整改的「事实保全」复核工具（M0-32，cmt-headers 的 A 区方法固化）。

归属：`lib`（构建脚本），见标准 S4.9 的迁移策略。

做法：对每个改动过的文件，从**基线（HEAD）版的注释**里抽出
「反引号标识符 + 全部数值字面量」，逐个检查是否仍出现在**新版注释**里；
把不再出现的列出来给人复核。

⚠️ 还有一条判断纪律（t8 实测）：**若新版比旧版更准，按「改写等价」处理，不要回退** ——
   例：静态缓冲算式旧注释写 `8×128×2`（过期常量），现行是 `32 × 1024 × 2`；
   `channel_others_refer` 已改名 `channel_has_writer`，**旧注释才是过期的那一方**。

⚠️ 这是【复核辅助】，不是门禁。A 区实测：首轮 53 处告警里 14 处是真缺失
（其余是改写后语义等价、或换到代码里去了）⇒ 信噪比约 1:3，必须人看一眼再决定。

用法：
    python3 tools/comment_fact_check.py [--base REV] [路径前缀 ...]
    --base 省略时，取「加入 docs/v1/注释整改要求.md 的那个提交」为基点
    （★ 必须给基点：各区都已提交，拿 HEAD 比会得到"没有改动文件"而失效）

⚠️ 只比【注释里的】记号；标识符挪到代码里去了也会被列出来 ⇒ 仍需人看一眼。
"""

# 文件级说明（标签写在 # 注释里，与本仓库其余文件的约定一致）。
#
# @brief 注释整改的「事实保全」复核工具：列出改名/重写之后再没出现过的记号。
# @resp   对每个改动过的文件，从基线版的注释里抽出「反引号标识符 + 数值字面量」，
#         逐个检查是否仍出现在新版注释里，把消失的列出来给人复核。
# @nonresp 不是门禁、不判定失败：输出是复核清单，信噪比约一比三，必须逐条人看。
#         也不改任何文件。
# @onfail 不因「有告警」而失败；只有 git 取不到基线内容这类环境问题才会表现为空输出。
#         是否回退某处改写由人决定（若新版比旧版更准，按改写等价处理，不要回退）。
from __future__ import annotations

import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
# 数值前面不能紧跟字母、减号或小数点，否则 M0-13 会拆出 13，标准条款号也会被拆开
# （参见 S5.3 那种写法：编号里的点会被当成小数）。
TOKEN_RE = re.compile(r"`([^`\n]{2,60})`|((?<![\w.\-])\d[\w.]*)")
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


def default_base() -> str:
    rev = subprocess.run(["git", "log", "--format=%H", "--diff-filter=A", "-1",
                          "--", "docs/v1/注释整改要求.md"],
                         cwd=ROOT, capture_output=True, text=True).stdout.strip()
    return rev or "HEAD"


def main(argv: list[str]) -> int:
    args = argv[1:]
    base = "HEAD"
    if "--base" in args:
        i = args.index("--base")
        base = args[i + 1]
        del args[i:i + 2]
    else:
        base = default_base()
    paths = args or ["src/", "include/", "user/", "test/", "verify/"]
    print(f"  基点: {base[:12]}")
    changed = subprocess.run(["git", "diff", "--name-only", base, "--", *paths],
                             cwd=ROOT, capture_output=True, text=True).stdout.split()
    if not changed:
        print("  没有相对 HEAD 的改动文件")
        return 0
    total = 0
    for rel in changed:
        if Path(rel).suffix not in (".cpp", ".hpp", ".h", ".S"):
            continue
        old = subprocess.run(["git", "show", f"{base}:{rel}"], cwd=ROOT,
                             capture_output=True, text=True).stdout
        new = (ROOT / rel).read_text(encoding="utf-8")
        new_text = comment_text(new)
        # ① 去掉反引号再找子串：D 区在 .S 与内核里统一不加反引号，
        #    若要求带反引号会把 Trap_frame / proc::trap_stack_top 这类整体误报为缺失。
        lost = sorted(f for f in facts(old) if f.replace("`", "") not in new_text)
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
