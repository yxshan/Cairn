#!/usr/bin/env python3
"""L4 台账的机械门禁：docs/v1/bug-ledger.tsv 的自证检查（参见 S6.7 的门禁表）。

归属：`lib`（构建脚本）。用法（只经 Makefile）：make gates-ledger

这份台账是"人搬、机器验"：内容由人从 42 份散文报告里逐条搬运（只搬运，不新造），
但"搬运是否可追溯"这件事必须能机械验证，否则它会退化成另一份散文。所以这里守住四件事：

  1. 形状：表头与列数固定，级别与状态的取值在枚举内，id 不重复；
  2. 出处：每行的「来源」必须指向真实存在、且在文件行数范围内的报告行；
  3. 对得上：id 里的 finding 编号必须真的出现在它引用的那些报告里（防张冠李戴）；
  4. 覆盖：docs/v1 下的每份报告要么被引用，要么在 tools/bug_ledger_zero.tsv 里
     登记"零 finding 及理由" —— 42 份一份不少。
"""

# 文件级说明（标签写在 # 注释里，与本仓库其余文件的约定一致）。
#
# @brief 结构化 bug 台账的自证门禁：形状、出处、编号对得上、42 份报告全覆盖。
# @resp   读 docs/v1/bug-ledger.tsv 与 tools/bug_ledger_zero.tsv，逐条校验并统计
#         （按状态、按级别、被引用报告数），打印台账摘要。
# @nonresp 不生成台账、不判断某条 finding 的定性是否正确 —— 那是人的工作；
#         也不修改任何文件。
# @onfail 形状不合法、出处行不存在或越界、编号在来源里找不到、报告既未被引用也未登记
#         零 finding 时返回非零退出码，并逐条列出。
#
# @see S6.7
# @see docs/v1/检查系统-L1L4.md

from __future__ import annotations

import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
LEDGER = ROOT / "docs" / "v1" / "bug-ledger.tsv"
ZERO = ROOT / "tools" / "bug_ledger_zero.tsv"

HEADER = ["id", "级别", "发现者", "文件:行", "判据", "状态", "修复提交", "来源"]
LEVELS = {"blocker", "high", "medium", "low", "unknown"}
STATUSES = {"closed", "open", "wonfixed"}
# 允许「文件:行」指向的目标根：代码与文档都可能被引用。
# 本任务盘点时的 42 份散文报告（docs/v1 在 2026-10-24 的快照）。
# 覆盖检查对着这份清单做：清单里的必须被引用或登记零 finding；此后新增的报告只提示、不失败，
# 免得别人再写一份报告就要来改门禁（那会变成门禁阻碍工作，而不是守门）。
REPORT_MANIFEST = (
    "README.md",
    "交接-V14进度.md",
    "修复-t10-V1V2V3V4.md",
    "子代理-t1-审计.md",
    "子代理-t10-修复说明.md",
    "子代理-t11-关闭确认.md",
    "子代理-t12-独立复核.md",
    "子代理-t13-修复说明.md",
    "子代理-t14-独立验证.md",
    "子代理-t15-修复说明.md",
    "子代理-t16-可写fs-方案.md",
    "子代理-t16-实现说明.md",
    "子代理-t17-验证报告.md",
    "子代理-t18-修复说明.md",
    "子代理-t19-独立验证.md",
    "子代理-t2-审计.md",
    "子代理-t20-修复说明.md",
    "子代理-t21-独立验证.md",
    "子代理-t22-第三波实现说明.md",
    "子代理-t23-独立验证.md",
    "子代理-t3-证据.md",
    "子代理-t4-修复说明.md",
    "子代理-t6-修复说明.md",
    "子代理-t8-独立验证.md",
    "子代理-v14-A1-浮点审计.md",
    "子代理-v14-B3-任务单.md",
    "子代理-v14-busybox-获取.md",
    "子代理-v14-实现说明.md",
    "待完成清单.md",
    "待实测与待定项.md",
    "注释整改-A.md",
    "注释整改-B.md",
    "注释整改-C.md",
    "注释整改-D.md",
    "注释整改-E.md",
    "注释整改-F.md",
    "注释整改-可读性修复.md",
    "注释整改-最终验证.md",
    "注释整改-构建与脚本.md",
    "注释整改要求.md",
    "现状报告.md",
    "设计参考-子系统实现.md",
)

LOC_ROOTS = ("src/", "include/", "user/", "tools/", "verify/", "docs/", "Makefile", "linker.ld")


def read_rows():
    if not LEDGER.exists():
        sys.exit(f"  x 台账不存在：{LEDGER.relative_to(ROOT)}")
    lines = LEDGER.read_text(encoding="utf-8").split("\n")
    if not lines or [c.strip() for c in lines[0].split("\t")] != HEADER:
        sys.exit("  x 表头不对，应为：" + "\t".join(HEADER))
    rows = []
    for i, ln in enumerate(lines[1:], 2):
        if not ln.strip():
            continue
        cells = ln.split("\t")
        if len(cells) != len(HEADER):
            sys.exit(f"  x 第 {i} 行的列数是 {len(cells)}，应为 {len(HEADER)}")
        rows.append((i, dict(zip(HEADER, cells))))
    return rows


def check_source(i, row, failures, report_text):
    """来源必须是 `报告文件:行`，且该行真的存在；编号要能在被引用的报告里找到。"""
    src = row["来源"]
    if not src.strip():
        failures.append(f"第 {i} 行（{row['id']}）：来源为空")
        return
    files = set()
    for ref in src.split("；"):
        ref = ref.strip()
        if ":" not in ref:
            failures.append(f"第 {i} 行（{row['id']}）：来源 {ref} 不是 文件:行")
            continue
        path_s, line_s = ref.rsplit(":", 1)
        p = ROOT / "docs" / "v1" / path_s
        if not p.exists():
            failures.append(f"第 {i} 行（{row['id']}）：来源文件不存在 {path_s}")
            continue
        n = len(p.read_text(encoding="utf-8").split("\n"))
        if not line_s.isdigit() or not (1 <= int(line_s) <= n):
            failures.append(f"第 {i} 行（{row['id']}）：来源 {ref} 的行号越界（该文件 {n} 行）")
            continue
        files.add(path_s)
        report_text[path_s] = p.read_text(encoding="utf-8")
    # 编号对得上：id 里报告代号之后的部分必须出现在被引用的报告文本里（编号写法参见 S6.7）。
    tokens = [t for t in row["id"].split("-")
              if re.fullmatch(r"[A-Z]{1,2}[0-9]{1,2}", t)]
    if tokens:
        hay = "\n".join(report_text[f] for f in files if f in report_text)
        for t in tokens:
            if t not in hay:
                failures.append(
                    f"第 {i} 行（{row['id']}）：编号 {t} 在被引用的报告里找不到（是不是记错了报告）")


def check_loc(i, row, failures):
    """「文件:行」要么是 unknown，要么指向存在的文件；带行号时不得越界。"""
    loc = row["文件:行"].strip()
    if loc == "unknown":
        return
    if ":" not in loc:
        failures.append(f"第 {i} 行（{row['id']}）：文件:行 缺行号列（{loc}）")
        return
    path_s = loc.rsplit(":", 1)[0]
    line_s = loc.rsplit(":", 1)[1]
    # `文件:unknown` 是合法写法：报告只给了文件名时如实标注，不猜行号。
    if not path_s.startswith(LOC_ROOTS):
        failures.append(f"第 {i} 行（{row['id']}）：{path_s} 不在允许的引用根里")
        return
    p = ROOT / path_s
    if not p.exists():
        # 已 closed 的行，路径不存在往往是【修复的结果】（例如把某个目录从版本控制里移除），
        # 不是台账写错。这时打提示而不计失败；未 closed 的行仍然照判。
        if row["状态"] in ("closed", "wonfixed"):
            print(f"   · 第 {i} 行（{row['id']}）：{path_s} 已不存在 —— 该行已 closed，"
                  f"文件消失可能正是修复的结果，不计为失败")
        else:
            failures.append(f"第 {i} 行（{row['id']}）：{path_s} 不存在")
        return
    if line_s.isdigit():
        n = len(p.read_text(encoding="utf-8", errors="replace").split("\n"))
        if not (1 <= int(line_s) <= n):
            failures.append(f"第 {i} 行（{row['id']}）：{loc} 行号越界（该文件 {n} 行）")


def commits() -> set[str]:
    """仓库里真实存在的提交号（短号前缀匹配即可）。"""
    r = subprocess.run(["git", "log", "--format=%H %h"], cwd=str(ROOT),
                       capture_output=True, text=True)
    out = set()
    for line in r.stdout.split("\n"):
        out.update(line.split())
    return out


def main() -> int:
    rows = read_rows()
    failures: list[str] = []
    report_text: dict[str, str] = {}
    known_commits = commits()
    # 没有 git 历史（git archive 导出、浅克隆、或根本没 .git）时，"查不到提交号"不是错 ——
    # 否则任何人拿到的导出第一步就撞红门禁。形状 / 出处行 / 覆盖这三项与 git 无关，仍然照查。
    have_git = bool(known_commits)
    if not have_git:
        print("  · 没有 git 历史（导出目录？）⇒ 跳过「修复提交」校验，其余三项照查")

    seen_ids: set[str] = set()
    for i, row in rows:
        if not row["id"].strip():
            failures.append(f"第 {i} 行：id 为空")
        if row["id"] in seen_ids:
            failures.append(f"第 {i} 行：id 重复 {row['id']}")
        seen_ids.add(row["id"])
        if row["级别"] not in LEVELS:
            failures.append(f"第 {i} 行（{row['id']}）：级别 {row['级别']} 不在枚举内")
        if row["状态"] not in STATUSES:
            failures.append(f"第 {i} 行（{row['id']}）：状态 {row['状态']} 不在枚举内")
        c = row["修复提交"].strip()
        if c != "unknown" and have_git and not any(k.startswith(c) for k in known_commits):
            failures.append(f"第 {i} 行（{row['id']}）：修复提交 {c} 不在 git 历史里")
        check_source(i, row, failures, report_text)
        check_loc(i, row, failures)

    # 覆盖：42 份报告一份不少 —— 被引用，或在零 finding 清单里登记了理由。
    cited = set()
    for _, row in rows:
        for ref in row["来源"].split("；"):
            if ":" in ref:
                cited.add(ref.strip().rsplit(":", 1)[0])
    zero: dict[str, str] = {}
    if ZERO.exists():
        for line in ZERO.read_text(encoding="utf-8").split("\n"):
            if not line.strip() or line.startswith("#"):
                continue
            parts = line.split("\t")
            if len(parts) >= 2:
                zero[parts[0]] = parts[1]
    reports = sorted(p.name for p in (ROOT / "docs" / "v1").glob("*.md"))
    for r in REPORT_MANIFEST:
        if r not in reports:
            failures.append(f"清单里的报告 {r} 已不存在（改名或删除？请同步 tools/bug_ledger_check.py）")
            continue
        if r not in cited and r not in zero:
            failures.append(
                f"报告 {r} 既没有被任何台账行引用，也没有在 tools/bug_ledger_zero.tsv 登记零 finding")
    for r in zero:
        if r not in reports:
            failures.append(f"tools/bug_ledger_zero.tsv 里的 {r} 已不存在")
    extra = [r for r in reports if r not in REPORT_MANIFEST]
    for r in extra:
        print(f"     提示：{r} 不在本任务盘点的 42 份清单里，未纳入台账（要纳入就新增行并引用它）")

    # 摘要：让"及时便捷收集 bug 数据"这件事一眼可见。
    print(f"  -- L4：结构化 bug 台账 docs/v1/bug-ledger.tsv --")
    print(f"     行数 {len(rows)}；被引用报告 {len(cited & set(REPORT_MANIFEST))}/{len(REPORT_MANIFEST)}；"
          f"零 finding 报告 {len(zero)}")
    for st in ("closed", "open", "wonfixed"):
        n = sum(1 for _, r in rows if r["状态"] == st)
        print(f"     {st:<9}{n:>3} 条")
    for lv in ("blocker", "high", "medium", "low", "unknown"):
        n = sum(1 for _, r in rows if r["级别"] == lv)
        print(f"     {lv:<9}{n:>3} 条")
    n_unknown_commit = sum(1 for _, r in rows if r["修复提交"].strip() == "unknown")
    print(f"     修复提交为 unknown 的 {n_unknown_commit} 条"
          f"（报告里没写提交号就如实写 unknown，不猜）")

    if failures:
        print()
        print("  x L4 台账未通过：")
        for f in failures:
            print(f"       . {f}")
        return 1
    print()
    print("  ✓ L4 台账通过：形状合法、出处可追溯、编号对得上、42 份报告全覆盖")
    return 0


if __name__ == "__main__":
    sys.exit(main())
