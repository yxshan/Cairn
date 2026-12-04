#!/usr/bin/env python3
"""文档数字的唯一来源：把"我们对外报的数字"变成可复算的。

@brief 计算并（可选）校验文档里报出的那几个数字，避免它们随代码漂移。
@resp   统计提交数、判据条数、Makefile 门禁条数、gate-audit 的门禁模式数、
        各口径源码行数、F11/F4 基线行数；每一项都打印它的【口径】。
        `--check` 校验 README.md 与 docs/v1/verify/V14.md 里由标记块包住的数字，
        `--write` 就地重写那两个标记块。
@nonresp 不解析散文里的数字（例如"约 29.7k 行"这种措辞）。散文部分改由人工跟这里对齐，
         并在措辞里写明口径 —— 脚本只能管住它自己写的那块。
@onfail `--check` 发现标记块与计算值不符时打印差异并非零退出。
@note 为什么要有它：这一轮发现文档里"判据 172 条""94/94 门禁""约 29.7k 行"全部是
      写下那一刻的快照，之后每加一条判据就失真一次。数字要么由脚本生成，
      要么就不该出现在文档里。
"""
from __future__ import annotations

import argparse
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

# 标记块：文档里由 `--write` 维护、由 `--check` 校验的那一段。
MARK_BEGIN = "<!-- doc-numbers:begin -->"
MARK_END = "<!-- doc-numbers:end -->"

# 这两个符号在注释里会被注释门禁拦下，所以这里只说明、不使用。
CODE_EXT = (".cpp", ".hpp", ".h", ".S")


def sh(cmd: list[str]) -> str:
    return subprocess.run(cmd, cwd=str(ROOT), capture_output=True, text=True).stdout


def tracked(dirs: list[str]) -> list[str]:
    """按目录取已跟踪和未忽略的新代码文件；按扩展名过滤（不用 git 的 glob，避免全局匹配）。"""
    out = sh(["git", "ls-files", "--cached", "--others", "--exclude-standard", *dirs]).splitlines()
    return [p for p in out if p.endswith(CODE_EXT)]


def count_lines(dirs: list[str]) -> tuple[int, int]:
    files = tracked(dirs)
    if not files:
        return 0, 0
    data = subprocess.run(["cat", *files], cwd=str(ROOT), capture_output=True).stdout
    return data.count(b"\n"), len(files)


def commits() -> int:
    return int(sh(["git", "rev-list", "--count", "HEAD"]).strip())


def criteria() -> int:
    return (ROOT / "user" / "b3.cpp").read_text(encoding="utf-8").count("report(")


def makefile_greps() -> tuple[int, int]:
    """(全部 grep -q 条数, 其中读 build/run.log 的条数)。"""
    text = (ROOT / "Makefile").read_text(encoding="utf-8", errors="replace")
    total = len(re.findall(r"grep\s+-q", text))
    on_log = len(re.findall(r"grep\s+-q[^\n]*run\.log", text))
    return total, on_log


def gate_audit_patterns() -> tuple[int, str]:
    """gate-audit 静态匹配出的门禁模式数，以及这个数字的来源。

    工具本身会因为 `build/run.log` 陈旧而拒绝执行（这是有意的设计），
    所以工具跑不通时退回静态匹配：从 Makefile 里取"读 run.log 的 grep -q"的
    【去重后的模式数】，并如实标注来源。
    """
    out = sh(["python3", "tools/gate_audit.py"])
    m = re.search(r"门禁\s*=\s*(\d+)", out)
    if m:
        return int(m.group(1)), "工具自报"

    text = (ROOT / "Makefile").read_text(encoding="utf-8", errors="replace")
    pats: set[str] = set()
    for line in text.splitlines():
        if not re.search(r"grep\s+-q", line) or "run.log" not in line:
            continue
        q = re.search(r"grep\s+-q[A-Za-z]*\s+'([^']+)'", line)
        if q:
            pats.add(q.group(1))
    return len(pats), "静态匹配（工具因日志陈旧拒绝执行）"


def baseline_rows() -> tuple[int, int, int, int]:
    """(F11 行, F4 行, 数据行, 文件总行数)。

    两者必须分开报：文件里有注释头，直接 `wc -l` 会多算。
    """
    text = (ROOT / "tools" / "l1_baseline.tsv").read_text(encoding="utf-8")
    rows = text.splitlines()
    data = [r for r in rows if r and not r.startswith("#")]
    f11 = sum(1 for r in data if r.startswith("F11"))
    f4 = sum(1 for r in data if r.startswith("F4"))
    return f11, f4, len(data), len(rows)


def collect() -> dict[str, str]:
    total_greps, on_log = makefile_greps()
    src, src_f = count_lines(["src"])
    inc, inc_f = count_lines(["include"])
    usr, usr_f = count_lines(["user"])
    tst, tst_f = count_lines(["test", "verify"])
    everything, every_f = count_lines(["."])
    gate_n, gate_src = gate_audit_patterns()
    f11, f4, base_data, base_file = baseline_rows()
    return {
        "commit": str(commits()),
        "criteria": str(criteria()),
        "make_grep": str(total_greps),
        "make_grep_log": str(on_log),
        "gate_patterns": str(gate_n),
        "gate_patterns_src": gate_src,
        "lines_src": str(src),
        "lines_include": str(inc),
        "lines_src_include": str(src + inc),
        "lines_plus_user": str(src + inc + usr),
        "lines_all_code": str(everything),
        "files_src_include": f"{src_f + inc_f}",
        "files_user": str(usr_f),
        "files_test_verify": str(tst_f),
        "files_all_code": str(every_f),
        "baseline_f11": str(f11),
        "baseline_f4": str(f4),
        "baseline_total": str(base_data),
        "baseline_file_lines": str(base_file),
        "lines_test_verify": str(tst),
    }


BLOCK_ORDER = [
    # 提交数【不进】标记块：每提交一次它就变，会让 --check 立刻失效。
    # 它仍在默认输出里打印（见 main），需要时人工引用。
    ("criteria", "判据（`user/b3.cpp` 的 `report(` 次数）"),
    ("make_grep", "`Makefile` 的 `grep -q` 条数"),
    ("make_grep_log", "其中读 `build/run.log` 的行数"),
    ("gate_patterns", "`gate-audit` 的门禁模式数（去重后）"),
    ("lines_src", "`src/` 行数"),
    ("lines_include", "`include/` 行数"),
    ("lines_src_include", "`src/` + `include/` 行数（这是「源码」的默认口径）"),
    ("lines_plus_user", "再加 `user/`"),
    ("lines_test_verify", "`test/` + `verify/` 行数"),
    ("lines_all_code", "全部 `.cpp/.hpp/.h/.S` 行数"),
    ("baseline_f11", "F11 基线行数"),
    ("baseline_f4", "F4 基线行数"),
    ("baseline_total", "基线数据行数（不含注释头）"),
    ("baseline_file_lines", "基线文件总行数（含注释头）"),
]


def render_block(vals: dict[str, str]) -> str:
    body = [MARK_BEGIN, "<!-- 本块由 tools/doc_numbers.py --write 生成，--check 校验；不要手改。 -->"]
    for key, label in BLOCK_ORDER:
        body.append(f"- {label}：**{vals[key]}**")
    body.append(MARK_END)
    return "\n".join(body)


def doc_paths() -> list[Path]:
    return [ROOT / "README.md", ROOT / "docs" / "v1" / "verify" / "V14.md"]


def cmd_write(vals: dict[str, str]) -> int:
    block = render_block(vals)
    for path in doc_paths():
        text = path.read_text(encoding="utf-8")
        pattern = re.compile(re.escape(MARK_BEGIN) + r".*?" + re.escape(MARK_END), re.S)
        if pattern.search(text):
            text = pattern.sub(block, text, count=1)
        else:
            text = text.rstrip() + "\n\n" + block + "\n"
        path.write_text(text, encoding="utf-8")
        print(f"  已更新 {path.relative_to(ROOT)}")
    return 0


def cmd_check(vals: dict[str, str]) -> int:
    expected = render_block(vals)
    bad = 0
    for path in doc_paths():
        text = path.read_text(encoding="utf-8")
        pattern = re.compile(re.escape(MARK_BEGIN) + r".*?" + re.escape(MARK_END), re.S)
        m = pattern.search(text)
        rel = path.relative_to(ROOT)
        if not m:
            print(f"  ✗ {rel}: 找不到标记块（先跑 --write）")
            bad += 1
            continue
        if m.group(0) == expected:
            print(f"  ✓ {rel}: 标记块与计算值一致")
            continue
        bad += 1
        print(f"  ✗ {rel}: 标记块与计算值不符")
        got = {ln.split("：")[0].strip("- ").strip(): ln.split("**")[-2] for ln in m.group(0).splitlines() if "**" in ln}
        for key, label in BLOCK_ORDER:
            want = vals[key]
            have = got.get(label)
            if have != want:
                print(f"      {label}: 文档 {have} / 实际 {want}")
    return 0 if bad == 0 else 1


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--check", action="store_true", help="校验文档标记块与计算值")
    ap.add_argument("--write", action="store_true", help="重写文档标记块")
    args = ap.parse_args()

    vals = collect()

    if args.write:
        return cmd_write(vals)
    if args.check:
        return cmd_check(vals)

    print("  口径说明：下面每一项都注明它算的是什么。\n")
    print(f"  提交数：{vals['commit']}（不进标记块：每次提交都变）")
    for key, label in BLOCK_ORDER:
        print(f"  {label}：{vals[key]}")
    print(f"\n  另：`src/` {vals['files_src_include']} 个代码文件（含 include），"
          f"`user/` {vals['files_user']} 个，`test/`+`verify/` {vals['files_test_verify']} 个，"
          f"全部代码文件 {vals['files_all_code']} 个。")
    print(f"  门禁模式数的来源：{vals['gate_patterns_src']}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
