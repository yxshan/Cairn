#!/usr/bin/env python3
"""L1 编译器层门禁：用 clang-tidy 把 F11 与 F4 变成可失败的检查（参见 S6.7 的门禁表）。

归属：`lib`（构建脚本）。用法（只经 Makefile，旗标由 Makefile 单一提供）：

    make gates-l1                 跑门禁
    make gates-l1-baseline        重新生成 tools/l1_baseline.tsv（仅用于登记存量）

为什么是 clang-tidy 而不是继续用正则（参见 docs/research/开发时检查系统调研.md）：
    · F11 要看函数体的行数与嵌套层数，词法器数不出来；
    · F4 的完整判定要看"命名空间作用域"这一层 AST 事实，正则只能看列 0 的裸定义；
    · 调研的结论是"把解析交给编译器"——本项目已经在这条路上踩过三次词法器的坑。

棘轮（ratchet）而不是一刀切（参见 docs/v1/检查系统-L1L4.md 的阈值策略一节）：
    F11 的实测存量很大（最长函数 1444 行），直接按 40 行卡死会让 `make gates` 立刻变红，
    而"变红之后把它注释掉"正是本项目反复吃过的亏。所以策略是：
      · 新增函数一律 ≤40 行、嵌套 ≤3 层，不过即失败；
      · 存量越线函数逐个登记在 tools/l1_baseline.tsv，只准变短不准变长；
      · 登记过的函数一旦不再越线，基线行必须删除（否则棘轮会悄悄松掉）。
"""

# 文件级说明（标签写在 # 注释里，与本仓库其余文件的约定一致）。
#
# @brief L1 门禁：clang-tidy 驱动的 F11 与 F4（两条规则的原文参见 S4.7 的规则表），
#        不得有可变对象）判定，带存量基线棘轮。
# @resp   逐 TU 跑 clang-tidy，解析两条检查的诊断，与 tools/l1_baseline.tsv 比对，
#         并打印每个存量偏离与新违规；--write-baseline 时重写基线文件。
# @nonresp 不编译、不链接、不产出任何构建产物（clang-tidy 只做语法与语义分析）；
#         也不判断"该函数是否真的应该拆"——只报告越线与棘轮是否被破坏。
# @onfail 出现未登记的越线、登记项变长、登记项已消失（棘轮需收紧）、或 clang-tidy 不可用时
#         返回非零退出码。不降级为警告、不跳过、不在缺工具时假装通过。
#
# @see S6.7
# @see docs/v1/检查系统-L1L4.md

from __future__ import annotations

import argparse
import concurrent.futures
import os
import re
import shlex
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BASELINE = ROOT / "tools" / "l1_baseline.tsv"

# F11 的两个阈值（参见 S4.7 F11 的原文：≤40 行、≤3 层嵌套）。
LINE_THRESHOLD = 40
NEST_THRESHOLD = 3

CHECKS = "readability-function-size,cppcoreguidelines-avoid-non-const-global-variables"
TIDY_CONFIG = (
    "{CheckOptions: {"
    f"readability-function-size.LineThreshold: {LINE_THRESHOLD}, "
    f"readability-function-size.NestingThreshold: {NEST_THRESHOLD}, "
    # 其余阈值一律关掉：F11 只谈行数与嵌套（参见 S4.7），不引入"语句数/分支数"这类新口径。
    "readability-function-size.StatementThreshold: none, "
    "readability-function-size.BranchThreshold: none, "
    "readability-function-size.ParameterThreshold: none, "
    "readability-function-size.VariableThreshold: none, "
    # F4 这一层取完整判定（规则原文参见 S4.7）：命名空间作用域里所有非 const 对象都算。
    # 实测它抓出 50 个 constinit 的模块状态对象（g_* 的数组/指针），它们正合该规则第二句
    # 许可的"单一命名的所有者"，但 AST 无法判断"是否只经模块接口访问"，所以不豁免、
    # 一律登记成存量偏离 —— 豁免要靠登记，不靠把判据写松。
    # 该选项显式写 false：实测设成 true 会让这条检查整体静默（50 项变 0 项），等于关掉门禁。
    "cppcoreguidelines-avoid-non-const-global-variables.AllowInternalLinkage: false"
    "}}"
)

# clang-tidy 的诊断行：`<path>:<line>:<col>: warning: <msg> [<check>]`
DIAG_RE = re.compile(r"^(?P<file>[^:]+):(?P<line>\d+):(?P<col>\d+): warning: (?P<msg>.*?)(?: \[(?P<check>[a-z0-9.,-]+)\])?$")
FUNC_RE = re.compile(r"function '(?P<name>[^']+)' exceeds")
VAR_RE = re.compile(r"variable '(?P<name>[^']+)' is non-const")
LINES_RE = re.compile(r"note: (?P<n>\d+) lines including")
NEST_RE = re.compile(r"note: nesting level (?P<lvl>\d+) starts here")


def config_drift() -> list[str]:
    """核对 .clang-tidy（编辑器读的那份）与本脚本的阈值是否一致。

    权威口径在本脚本（运行时用 --config 显式传给 clang-tidy）；.clang-tidy 只是让编辑器
    在写代码的当场就能看见同样三条规则。两处漂移时必须报错，否则"编辑器说没事、门禁说有事"。
    """
    f = ROOT / ".clang-tidy"
    if not f.exists():
        return [".clang-tidy 不见了（编辑期就没有 L1 规则可看）"]
    text = f.read_text(encoding="utf-8")
    want = [
        f"readability-function-size.LineThreshold: {LINE_THRESHOLD}",
        f"readability-function-size.NestingThreshold: {NEST_THRESHOLD}",
        "cppcoreguidelines-avoid-non-const-global-variables.AllowInternalLinkage: false",
        "readability-function-size",
        "cppcoreguidelines-avoid-non-const-global-variables",
    ]
    return [f".clang-tidy 与本脚本的判据不一致：缺 «{w}»" for w in want if w not in text]


def tu_list() -> list[Path]:
    """内核的翻译单元。头文件里 inline 函数由这些 TU 的分析连带覆盖（header-filter 放开）。"""
    return sorted(p for p in (ROOT / "src").rglob("*.cpp"))


def run_tidy(tidy: str, flags: list[str], tu: Path) -> str:
    """跑一个 TU，返回原始输出。诊断统一走 stdout，stderr 里只有 clang-tidy 自己的报错。"""
    cmd = [
        tidy, str(tu),
        f"--checks=-*,{CHECKS}",
        "--header-filter=.*/(src|include)/.*",
        "--use-color=0",
        "--quiet",
        f"--config={TIDY_CONFIG}",
    ]
    # `--` 之后的旗标原样交给编译器前端：与真实构建用同一份（由 Makefile 单一提供）。
    cmd += ["--"] + flags
    r = subprocess.run(cmd, capture_output=True, text=True, cwd=str(ROOT))
    return r.stdout + r.stderr


def parse(out: str) -> tuple[dict, dict]:
    """从 clang-tidy 输出里取出 F11 与 F4 命中。

    返回 (f11, f4)：
      f11[(file, func)] = {"lines": int, "nest": int|None, "loc": (line, col)}
      f4[(file, var)]   = {"loc": (line, col)}

    ★ 为什么自己配对 note：clang-tidy 只把"行数"和"第一次越级的层号"放在紧跟着的 note 行里，
      没有机器可读输出格式。这里按"警告行 + 其后连续的 note 行"配对 —— 实测就是这个形状。
    """
    f11: dict[tuple[str, str], dict] = {}
    f4: dict[tuple[str, str], dict] = {}
    cur = None          # 当前正在收集 note 的 F11 记录键
    for raw in out.splitlines():
        m = DIAG_RE.match(raw.strip())
        if m:
            msg, check = m.group("msg"), (m.group("check") or "")
            path = os.path.relpath(os.path.abspath(m.group("file")), str(ROOT))
            line = int(m.group("line"))
            if "avoid-non-const-global-variables" in check:
                vm = VAR_RE.search(msg)
                if vm:
                    # extern 是【声明】不是【定义】：它不新增存储，也不引入可变的全局状态。
                    # clang-tidy 对头文件里的 extern 也会报；照单全收就会把同两个对象数两遍
                    # （声明一次 + 定义一次），基线因此被灌水 —— 每搬一个全局变量就多一行债。
                    # 这里按"命中行是不是 extern"判断，跳过声明、只记定义。
                    decl = ""
                    src_path = ROOT / path
                    if src_path.exists():
                        lines = src_path.read_text(encoding="utf-8", errors="replace").split("\n")
                        if 1 <= line <= len(lines):
                            decl = lines[line - 1]
                    # 只跳过【纯声明】：以 extern 开头、且注释之外没有初始化器。
                    # 三条都必须区分（独立复核实测确认的）：
                    #   `extern bool g;`        => 声明，跳过；
                    #   `extern bool g = true;` => 定义（带初始化器），【必须报】；
                    #   `lib::u64 g = 0; // 见 extern 声明` => 定义，注释里出现 extern
                    #                               与声明无关，【必须报】（旧实现用行内
                    #                               任意位置匹配，会把它误跳过，已实测出假阴性）。
                    code = decl.split("//", 1)[0]
                    is_pure_decl = bool(re.match(r"\s*extern\b", decl)) and "=" not in code
                    if not is_pure_decl:
                        f4.setdefault((path, vm.group("name")), {"loc": (line, int(m.group("col")))})
                cur = None
                continue
            if "readability-function-size" in check or "exceeds recommended size" in msg:
                fm = FUNC_RE.search(msg)
                if fm:
                    key = (path, fm.group("name"))
                    f11.setdefault(key, {"lines": 0, "nest": None, "loc": (line, int(m.group("col")))})
                    cur = key
                continue
            cur = None
            continue
        s = raw.strip()
        if cur is None:
            continue
        lm = LINES_RE.search(s)
        if lm:
            f11[cur]["lines"] = max(f11[cur]["lines"], int(lm.group("n")))
            continue
        nm = NEST_RE.search(s)
        if nm:
            lvl = int(nm.group("lvl"))
            if f11[cur]["nest"] is None or lvl > f11[cur]["nest"]:
                f11[cur]["nest"] = lvl
    return f11, f4


def measure(tidy: str, flags: list[str], jobs: int) -> tuple[dict, dict]:
    """并发跑完全部 TU，按 (文件, 符号) 去重 —— 头文件里的 inline 函数会被多个 TU 重复报出。"""
    tus = tu_list()
    if not tus:
        sys.exit("  x 未找到 src/**/*.cpp —— L1 门禁没有扫描对象")
    f11: dict[tuple[str, str], dict] = {}
    f4: dict[tuple[str, str], dict] = {}
    with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as pool:
        outs = list(pool.map(lambda t: run_tidy(tidy, flags, t), tus))
    for out in outs:
        if "error:" in out and "clang-tidy" in out and "Unable to" in out:
            sys.exit("  x clang-tidy 运行失败，原始输出片段：\n" + out[:2000])
        a, b = parse(out)
        for k, v in a.items():
            slot = f11.setdefault(k, {"lines": 0, "nest": None, "loc": v["loc"]})
            slot["lines"] = max(slot["lines"], v["lines"])
            if v["nest"] is not None:
                slot["nest"] = max(slot["nest"] or 0, v["nest"])
        for k, v in b.items():
            f4.setdefault(k, v)
    return f11, f4


# ---------- 基线（棘轮）----------
# 形态与 tools/comment_baseline.tsv 一致：一行一个存量偏离，只为「不增加」而存在。
# 列：检查 / 文件 / 符号 / 指标 / 基线值 / 说明
BASELINE_HEADER = (
    "# L1 门禁的存量基线（棘轮）。维护：make gates-l1-baseline（会整体重写本文件）。\n"
    "# 语义：登记过的符号只准变短/变浅，不准变长；一旦不再越线，必须删除对应行。\n"
    "# 列：检查<TAB>文件<TAB>符号<TAB>指标<TAB>基线值<TAB>说明\n"
    "# 指标 lines 的值是实测行数；nest 的值是 clang-tidy 能给出的下界（它只报第一次越级的层号）。\n"
)


def load_baseline() -> dict[tuple[str, str, str], dict]:
    """读基线。键 = (检查, 文件, 符号)，值 = {metric: value}。"""
    out: dict[tuple[str, str, str], dict] = {}
    if not BASELINE.exists():
        return out
    for line in BASELINE.read_text(encoding="utf-8").split("\n"):
        if not line.strip() or line.startswith("#"):
            continue
        parts = line.split("\t")
        if len(parts) < 5:
            continue
        check, f, sym, metric, val = parts[0], parts[1], parts[2], parts[3], parts[4]
        # 命名空间可变对象那条检查的登记行没有数值指标（那一列是 `-`）：只需登记这一事实。
        out.setdefault((check, f, sym), {})
        if val.isdigit():
            out[(check, f, sym)][metric] = int(val)
    return out


def write_baseline(f11: dict, f4: dict) -> None:
    """按当前实测整体重写基线 —— 只在显式要求时调用，绝不隐式放宽。"""
    rows = [BASELINE_HEADER]
    for (f, sym) in sorted(f11):
        v = f11[(f, sym)]
        note = "存量越线函数，只准变短"
        if v["lines"]:
            rows.append(f"F11\t{f}\t{sym}\tlines\t{v['lines']}\t{note}\n")
        if v["nest"] is not None:
            rows.append(f"F11\t{f}\t{sym}\tnest\t{v['nest']}\t{note}\n")
    for (f, sym) in sorted(f4):
        rows.append(f"F4\t{f}\t{sym}\t-\t-\t命名空间作用域可变对象；登记后只准减少\n")
    BASELINE.write_text("".join(rows), encoding="utf-8")
    print(f"  ✓ 已写入基线 {BASELINE.relative_to(ROOT)}："
          f"F11 {len(f11)} 项、F4 {len(f4)} 项")


def check(f11: dict, f4: dict) -> list[str]:
    """棘轮判定：新违规失败、变长失败、登记项消失也失败（否则棘轮会松）。"""
    base = load_baseline()
    failures: list[str] = []

    for (f, sym), v in sorted(f11.items()):
        key = ("F11", f, sym)
        b = base.get(key)
        if b is None:
            what = []
            if v["lines"]:
                what.append(f"{v['lines']} 行 > 上限 {LINE_THRESHOLD}")
            if v["nest"] is not None:
                what.append(f"嵌套 > {NEST_THRESHOLD} 层")
            failures.append(
                f"F11（新增违规）{f}:{v['loc'][0]} 函数 {sym} —— " + "；".join(what)
                + "（新函数必须直接合规；确属存量的历史债要显式登记）")
            continue
        if v["lines"] and b.get("lines") is not None and v["lines"] > b["lines"]:
            failures.append(
                f"F11（棘轮被撑大）{f}:{v['loc'][0]} 函数 {sym} —— "
                f"{v['lines']} 行 > 基线 {b['lines']} 行")
        if v["nest"] is not None and "nest" not in b:
            failures.append(
                f"F11（棘轮被撑大）{f}:{v['loc'][0]} 函数 {sym} —— 基线只登记了行数，"
                f"现在嵌套也越线了（{NEST_THRESHOLD} 层上限）")

    for (f, sym) in sorted(f4):
        if ("F4", f, sym) not in base:
            failures.append(
                f"F4（新增违规）{f} 命名空间作用域可变对象 {sym}"
                "（F4：不得有可变对象；模块私有状态请用内部链接并登记）")

    # 棘轮的另一半：登记项不再越线时基线必须收紧；留着它等于给未来的回归开绿灯。
    for (kind, f, sym) in sorted(base):
        present = f11.get((f, sym)) if kind == "F11" else f4.get((f, sym))
        if not present:
            failures.append(
                f"{kind}（基线待收紧）{f} {sym} 已不再越线，"
                f"请从 tools/l1_baseline.tsv 删除该行（否则将来回退会被这条基线放过）")
    return failures


def main() -> int:
    ap = argparse.ArgumentParser(description="L1 门禁：F11 / F4 的 clang-tidy 判定")
    ap.add_argument("--tidy", required=True, help="clang-tidy 可执行文件（Makefile 传入）")
    ap.add_argument("--flags", required=True, help="编译旗标（Makefile 传入，唯一来源）")
    ap.add_argument("--jobs", type=int, default=min(8, os.cpu_count() or 4))
    ap.add_argument("--write-baseline", action="store_true")
    args = ap.parse_args()

    if not Path(args.tidy).exists():
        print(f"  x 找不到 clang-tidy：{args.tidy}")
        print("    本项目的工具链路径写死在 Makefile（参见 S4.8），不做静默降级。")
        return 1

    flags = shlex.split(args.flags)
    f11, f4 = measure(args.tidy, flags, max(1, args.jobs))

    if args.write_baseline:
        write_baseline(f11, f4)
        return 0

    print(f"  -- L1/F11：函数 ≤{LINE_THRESHOLD} 行、嵌套 ≤{NEST_THRESHOLD} 层"
          f"（clang-tidy readability-function-size，带存量基线棘轮）--")
    if f11:
        for (f, sym), v in sorted(f11.items()):
            marks = []
            if v["lines"]:
                marks.append(f"{v['lines']} 行")
            if v["nest"] is not None:
                marks.append("嵌套越级")
            print(f"     . {f}:{v['loc'][0]}  {sym}  ({'，'.join(marks)})  已登记为存量偏离")
    else:
        print("     ✓ 全部函数合规")

    print(f"  -- L1/F4：命名空间作用域不得有可变对象"
          f"（clang-tidy avoid-non-const-global-variables；内部链接的模块私有状态除外）--")
    if f4:
        for (f, sym), v in sorted(f4.items()):
            print(f"     . {f}:{v['loc'][0]}  {sym}  已登记为存量偏离")
    else:
        print("     ✓ 无可变命名空间作用域对象")

    base = load_baseline()
    n_f11_base = sum(1 for k in base if k[0] == "F11")
    n_f4_base = sum(1 for k in base if k[0] == "F4")
    print(f"     基线：F11 {n_f11_base} 项、F4 {n_f4_base} 项"
          f"（tools/l1_baseline.tsv；只准减少，见 docs/v1/检查系统-L1L4.md）")

    failures = check(f11, f4) + config_drift()
    print()
    if failures:
        print("  x L1 门禁未通过：")
        for x in failures:
            print(f"       . {x}")
        return 1
    print("  ✓ L1 门禁通过（无新增越线，无棘轮被撑大，无待收紧的基线行）")
    return 0


if __name__ == "__main__":
    sys.exit(main())
