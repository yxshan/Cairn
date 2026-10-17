#!/usr/bin/env python3
"""S6.7 门禁 —— 关键词级实现。

归属：`lib`（构建脚本），见标准 S6.7 的门禁归属表。
用法：python3 tools/gates.py

⚠️ 已知局限（如实标注，不在脚本里假装做到）：
   本脚本是**词法级**的，不是 AST 级。它先剥掉注释与字符串字面量，再做模式匹配。
   真正需要 AST 的三项**尚未实现**，脚本会在末尾列出它们：
     · F1 的"调用图"（现在只能查关键词，查不出间接调用 arch::）
     · F4 的"命名空间作用域可变对象"的完整判定（现在只查顶层裸定义）
     · F11 的函数长度与嵌套深度（clang-tidy 未接入）
"""

# 文件级说明（标签写在 # 注释里，与本仓库其余文件的约定一致）。
#
# @brief 门禁的词法级实现：把「注释规范」与几条硬约束变成可复跑的检查。
# @resp   扫描源码树，检查纯核心无效果、每个纯核心有断言、命名空间作用域无可变对象、
#         `reinterpret_cast` 的落点、注释规范（粗体、分级符号、裸内部编号、标签表、
#         模块头），以及源码树里没有残留的编辑器/变异备份。
# @nonresp 不是 AST 级工具：调用图、成员级可变对象、函数长度与嵌套深度这三项做不到，
#         脚本在结尾如实列出。也不自动修复任何问题。
# @onfail 任何一项不通过就打印逐条原因并返回非零退出码，不降级为警告、不跳过。
#         三项已知做不到的检查在结尾显式列出，避免读者误以为它们已被覆盖。

from __future__ import annotations

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


# ---------- 注释规范（参见 S4.9 与 ADR-0021）----------
# 只扫注释行（普通门禁会先剥注释，这里正相反）。
COMMENT_SCOPE = ("src", "include", "user", "test", "verify")
MARK_RE = re.compile(r"\*\*|★|→|⇒")
CODE_RE = re.compile(
    # 每个内部编号都要【前后都有词边界】，否则会误命中单词内部：
    #   `ELF64` 里的 F64、`wait4` 里的 t4 都会被误判（D 区整改时实测到，参见当时的记录）。
    r"\bADR-\d{3,4}\b|\bS[0-9]\.[0-9]\b|\bF[0-9]{1,2}\b|\bC[0-9]\b"
    r"|\bP0-[0-9]\b|\bt[0-9]{1,2}\b|\bV[0-9]{1,2}\b")


def comment_counts(path: Path) -> tuple[int, int, int]:
    """返回 (B1 Markdown 粗体, B2+B3 ★/→/⇒, B4 无解释的内部编号) 的行数。"""
    b1 = b23 = b4 = 0
    for line in path.read_text(encoding="utf-8").split("\n"):
        s = line.strip()
        if not (s.startswith("//") or s.startswith("/*") or s.startswith("*")):
            continue
        if MARK_RE.search(s):
            # 文档块的起止符（斜杠加两颗星、两颗星加斜杠）本身不是 Markdown 粗体，
            # 所以那两个星号不计入 B1。
            body = s
            if body.startswith("/**"):
                body = body[3:]
            if body.endswith("*/"):
                body = body[:-2]
            if "**" in body:
                b1 += 1
            if "★" in s or "→" in s or "⇒" in s:
                b23 += 1
        if CODE_RE.search(s) and "参见" not in s and "@see" not in s:
            b4 += 1
    return b1, b23, b4


# 标签表（参见 S4.9.4b）：共 14 个，新增须走 ADR-0021 修订。@ 开头的词必须在此表内。
KNOWN_TAGS = frozenset({
    "resp", "nonresp", "onfail",
    "brief", "param", "return", "pre", "post", "invariant",
    "irq", "warning", "note", "see", "todo",
})
TAG_RE = re.compile(r"@([A-Za-z_][A-Za-z0-9_]*)")


def check_tags() -> list[str]:
    """注释里 @ 开头的词必须是 S4.9.4b 的固定标签，防 @parm 之类别字。"""
    failures: list[str] = []
    for d in COMMENT_SCOPE:
        for f in sorted((ROOT / d).rglob("*")):
            if f.suffix not in (".cpp", ".hpp", ".h", ".S"):
                continue
            rel = f.relative_to(ROOT).as_posix()
            for i, line in enumerate(f.read_text(encoding="utf-8").split("\n"), 1):
                t = line.strip()
                if not (t.startswith("//") or t.startswith("/*") or t.startswith("*")):
                    continue
                for m in TAG_RE.findall(t):
                    if m not in KNOWN_TAGS:
                        failures.append(
                            f"S4.9.4b：{rel}:{i} 用了未知标签 @{m}"
                            f"（标签表见 S4.9.4b，共 {len(KNOWN_TAGS)} 个）")
    return failures


# 构建脚本与工具：它们不是 C/C++，注释符号是 `#`（Makefile/.py/.sh）或 `/* */`（.ld）。
# 这些文件原先【完全在门禁之外】：注释整改中实测出 96 处违规，门禁却一路绿。
BUILD_SCRIPT_FILES = ("Makefile", "linker.ld", "user/user.ld")
BUILD_SCRIPT_DIRS = ("tools",)
BUILD_SCRIPT_SUFFIXES = (".py", ".sh")


def build_script_paths():
    for name in BUILD_SCRIPT_FILES:
        p = ROOT / name
        if p.exists():
            yield p
    for d in BUILD_SCRIPT_DIRS:
        for p in sorted((ROOT / d).rglob("*")):
            if p.suffix in BUILD_SCRIPT_SUFFIXES and "__pycache__" not in p.as_posix():
                yield p


def build_script_comment_lines(path):
    """按类型取注释行：Makefile/.py/.sh 用 `#`；.ld 用 `/* */`/`//`。
    ★ errors="replace"：仓库里混着被跟踪的 .pyc，严格解码会让这个函数崩掉（t13 实测）。"""
    out = []
    is_hash = path.name == "Makefile" or path.suffix in (".py", ".sh")
    for line in path.read_text(encoding="utf-8", errors="replace").split("\n"):
        t = line.strip()
        if is_hash:
            if t.startswith("#"):
                out.append(t)
        elif t.startswith("/*") or t.startswith("*") or t.startswith("//"):
            out.append(t)
    return out


def check_build_scripts() -> list[str]:
    """构建脚本也要过 B1–B4 与标签白名单（不要求 /** */ 模块头 —— 它们不是 C）。"""
    failures: list[str] = []
    for p in build_script_paths():
        rel = p.relative_to(ROOT).as_posix()
        for i, s in enumerate(build_script_comment_lines(p), 1):
            body = s[3:] if s.startswith("/**") else s
            if body.endswith("*/"):
                body = body[:-2]
            if "**" in body:
                failures.append(f"S4.9：{rel} 注释里有 Markdown 粗体（B1）")
            if "★" in s or "→" in s or "⇒" in s:
                failures.append(f"S4.9：{rel} 注释里有 ★ / → / ⇒（B2/B3）")
            if CODE_RE.search(s) and "参见" not in s and "@see" not in s:
                failures.append(f"S4.9：{rel} 注释里有未解释的内部编号（B4）：{s[:50]}")
            for tag in TAG_RE.findall(s):
                if tag not in KNOWN_TAGS:
                    failures.append(f"S4.9.4b：{rel} 用了未知标签 @{tag}")
    return failures


def check_module_headers() -> list[str]:
    """每个源文件的第一段块注释必须是模块头，且含 @brief（要求文档 §二.1 / S4.9.2）。

    ★ `.S` 例外：汇编的模块头用 `/* */` 即可（要求文档 §二.1 的汇编条款）。
    ★ 口径：取【文件里第一段块注释】当作模块头 —— 不按行号猜，避免误认函数文档块。
    """
    failures: list[str] = []
    for d in COMMENT_SCOPE:
        for f in sorted((ROOT / d).rglob("*")):
            if f.suffix not in (".cpp", ".hpp", ".h", ".S"):
                continue
            rel = f.relative_to(ROOT).as_posix()
            src = f.read_text(encoding="utf-8")
            m = re.search(r"/\*.*?\*/", src, re.S)
            if not m:
                failures.append(f"S4.9.2：{rel} 没有模块头注释块")
                continue
            head = m.group(0)
            if f.suffix != ".S" and not head.startswith("/**"):
                failures.append(f"S4.9.2：{rel} 的模块头不是 /** */ 文档块（汇编才有 /* */ 例外）")
            if "@brief" not in head:
                failures.append(f"S4.9.2：{rel} 的模块头缺 @brief")
    return failures


def load_comment_baseline() -> dict[str, tuple[int, int, int]]:
    out: dict[str, tuple[int, int, int]] = {}
    f = ROOT / "tools" / "comment_baseline.tsv"
    if not f.exists():
        return out
    for line in f.read_text(encoding="utf-8").split("\n"):
        if not line.strip() or line.startswith("#"):
            continue
        parts = line.split("\t")
        if len(parts) != 4:
            continue
        out[parts[0]] = (int(parts[1]), int(parts[2]), int(parts[3]))
    return out


def check_comments() -> tuple[list[str], int, int, int]:
    """棘轮：每个文件不得超过自己的基线；不在基线里的新文件必须为 0。"""
    base = load_comment_baseline()
    failures: list[str] = []
    seen: set[str] = set()
    tot = [0, 0, 0]
    for d in COMMENT_SCOPE:
        for f in sorted((ROOT / d).rglob("*")):
            if f.suffix not in (".cpp", ".hpp", ".h", ".S"):
                continue
            rel = f.relative_to(ROOT).as_posix()
            seen.add(rel)
            got = comment_counts(f)
            tot = [tot[i] + got[i] for i in range(3)]
            lim = base.get(rel, (0, 0, 0))
            if any(got[i] > lim[i] for i in range(3)):
                failures.append(
                    f"S4.9：{rel} 超过注释基线 —— "
                    f"B1 {got[0]}/{lim[0]}、B2B3 {got[1]}/{lim[1]}、B4 {got[2]}/{lim[2]}"
                    f"（新写的注释必须合规，见 S4.9.3）")
    # 基线里登记过、但文件已删除或改名，就提醒维护基线
    for rel in base:
        if rel not in seen:
            failures.append(f"S4.9：基线里的 {rel} 已不存在，请从 tools/comment_baseline.tsv 删除该行")
    return failures, tot[0], tot[1], tot[2]


def strip_comments_and_literals(src: str) -> str:
    """剥掉 /* */、// 注释与字符串/字符字面量，保留换行以维持行号。"""
    out = []
    i, n = 0, len(src)
    while i < n:
        c = src[i]
        if c == "/" and i + 1 < n and src[i + 1] == "*":
            j = src.find("*/", i + 2)
            j = n if j < 0 else j + 2
            out.append("\n" * src.count("\n", i, j))
            i = j
        elif c == "/" and i + 1 < n and src[i + 1] == "/":
            j = src.find("\n", i)
            i = n if j < 0 else j
        elif c == "'" and i > 0 and (src[i - 1].isalnum() or src[i - 1] == "_"):
            # C++14 的数字分隔符：0x0000'0000、1'234'567。
            # 初版把里面的撇号当成字符字面量的起始，于是吃掉整行往后 —— 门禁因此在
            # 被截断的源码上做扫描，静默漏报（`reinterpret_cast` 就是这么漏掉的）。
            out.append(c)
            i += 1
        elif c in ('"', "'"):
            quote = c
            i += 1
            while i < n and src[i] != quote:
                i += 2 if src[i] == "\\" else 1
            i += 1
            out.append('""')
        else:
            out.append(c)
            i += 1
    return "".join(out)


def sources(pattern: str) -> list[Path]:
    return sorted(p for p in ROOT.glob(pattern) if p.is_file())


def main() -> int:
    failures: list[str] = []
    # 扫描范围（参见 ADR-0019）：非模板在 src/，模板在 include/
    cores = sources("src/**/core_*.cpp") + sources("include/**/core_*.hpp")
    if not cores:
        print("  ✗ 未找到任何 core_* 文件 —— F1 的分离没有被执行")
        return 1

    # ---------- 门禁 F1：纯核心不得含效果（参见 S6.7 的门禁表）----------
    # ⚠️ `arch::` 的调用未必是效果：`pte_is_leaf(p)` 之类是 `constexpr` 谓词。
    #    词法代理分不出"constexpr 调用"与"真效果"，所以用豁免清单制
    #    （与门禁 C4 同样的做法，参见 C4）：清单内的名字不算效果，
    #    清单外的 `arch::` 调用一律算。
    #    这是 M0-13 才发现的 —— 从 M0-7 起它一直误报 `vm/core_map.cpp`，
    #    而我此前总是 `grep` 过滤门禁输出，没看见。
    CONSTEXPR_ARCH = r"(?:Pte[A-Za-z]*|pte_is_[a-z_]+|make_[a-z_]+_pte|pte_pa)"
    effect = re.compile(
        r"\bvolatile\b|\b__asm\b|\basm\b|"
        r"\b(?:arch|dev)::(?!" + CONSTEXPR_ARCH + r"\b)[A-Za-z_][A-Za-z0-9_]*\s*\(|"
        r"\bmalloc\b|\bcalloc\b"
        r"|\boperator\s+new\b|\bfree\b"
    )
    print("  -- F1：纯核心不得出现效果（volatile / asm / arch::调用(除 constexpr 谓词) / 分配）--")
    for f in cores:
        hits = [
            (i, ln.strip())
            for i, ln in enumerate(strip_comments_and_literals(f.read_text(encoding="utf-8")).splitlines(), 1)
            if effect.search(ln)
        ]
        rel = f.relative_to(ROOT)
        if hits:
            failures.append(f"F1：{rel} 含效果")
            for i, ln in hits:
                print(f"     ✗ {rel}:{i}  {ln[:70]}")
        else:
            print(f"     ✓ {rel}")

    # ---------- 门禁 F2：每个纯核心至少一条 static_assert（参见 S6.7 的门禁表）----------
    print("  -- F2：每个**含定义的** core_* 文件至少一条 static_assert（纯粹性证明）--")
    # 口径（参见 ADR-0019 §1.3）：每个定义纯函数的 core_* 文件都要有断言。
    # 只含声明的头文件合法地一条都没有——豁免，但要显式报出来，不能静默跳过。
    body = re.compile(r"\)\s*(?:const\s+)?(?:noexcept\s*)?(?:->[^{;]*)?\{|\{\s*return\b")
    total_sa = 0
    for f in cores:
        cleaned = strip_comments_and_literals(f.read_text(encoding="utf-8"))
        n = len(re.findall(r"\bstatic_assert\s*\(", cleaned))
        total_sa += n
        rel = f.relative_to(ROOT)
        if n > 0:
            print(f"     ✓ {rel}  {n} 条")
        elif not body.search(cleaned):
            print(f"     – {rel}  仅声明（无函数体），免检")
        else:
            failures.append(f"F2：{rel} 有函数定义但无 static_assert")
            print(f"     ✗ {rel}  0 条（有函数定义）")
    print(f"     合计 {total_sa} 条（范围：src/**/core_*.cpp + include/**/core_*.hpp）")

    # ---------- 门禁 F4：命名空间作用域不得有可变对象（参见 S6.7 的门禁表）----------
    # 词法级近似：只看"列 0 起始"的定义，且排除函数定义与已知关键字。
    print("  -- F4：命名空间作用域的可变对象（词法级近似）--")
    decl = re.compile(
        r"^(?P<qual>(?:static\s+|inline\s+|constinit\s+|const\s+|constexpr\s+)*)"
        r"(?P<ty>[A-Za-z_][\w:<>,\s\*&\[\]]*?)\s+"
        r"(?P<name>[A-Za-z_]\w*)\s*(?P<tail>=[^;]*)?;"
    )
    skip = re.compile(r"^(using|typedef|template|struct|class|enum|namespace|static_assert|extern|return)\b")
    cands = 0
    for f in sources("src/**/*.cpp") + sources("include/**/*.hpp"):
        cleaned = strip_comments_and_literals(f.read_text(encoding="utf-8"))
        for i, ln in enumerate(cleaned.splitlines(), 1):
            if not ln or ln[0].isspace() or skip.match(ln):
                continue
            m = decl.match(ln)
            if not m:
                continue
            if "(" in ln.split("=")[0]:      # 函数定义/声明，不是变量
                continue
            qual = m.group("qual")
            if any(k in qual for k in ("const", "constexpr", "constinit")):
                continue
            cands += 1
            print(f"     ✗ {f.relative_to(ROOT)}:{i}  {ln.strip()[:70]}")
    if cands == 0:
        print("     ✓ 未发现未标 const / constexpr / constinit 的顶层变量")
    else:
        failures.append(f"F4：{cands} 处候选")

    # ---------- 门禁 C4（参见 ADR-0015）：reinterpret_cast 只准出现在 arch/ ----------
    print("  -- C4/ADR-0015：`reinterpret_cast` 只准出现在 `src/arch/`（豁免清单制）--")
    offenders = []
    for f in sources("src/**/*.cpp") + sources("src/**/*.S") + sources("include/**/*.hpp"):
        rel = f.relative_to(ROOT)
        if str(rel).startswith("src/arch/"):
            continue
        cleaned = strip_comments_and_literals(f.read_text(encoding="utf-8"))
        for i, ln in enumerate(cleaned.splitlines(), 1):
            if "reinterpret_cast" in ln:
                offenders.append(f"{rel}:{i}")
    if offenders:
        for o in offenders:
            print(f"     ✗ {o}")
        failures.append(f"C4：{len(offenders)} 处 reinterpret_cast 在 arch 之外")
    else:
        n_arch = 0
        for f in sources("src/arch/**/*.cpp"):
            n_arch += strip_comments_and_literals(f.read_text(encoding="utf-8")).count("reinterpret_cast")
        print(f"     ✓ arch 之外 0 处；arch 内 {n_arch} 处（登记在 ADR-0015 §1.5）")

    print("  S4.9 注释规范（ADR-0021）—— 棘轮门禁")
    cmt_fail, c1, c23, c4 = check_comments()
    cmt_fail.extend(check_tags())
    cmt_fail.extend(check_module_headers())
    cmt_fail.extend(check_build_scripts())
    if cmt_fail:
        failures.extend(cmt_fail)
    else:
        print(f"     \u2713 无文件超过基线（存量 B1={c1} B2B3={c23} B4={c4}，仅要求不增加）")

    # ---------- 门禁 K6（参见 t20 的整改记录）：源码树不得留编辑器/变异备份 ----------
    # 为什么进"门禁"而不是只删一次：`*.bak` 被 .gitignore 挡住，于是 `git status`
    # 看不见它，结果"工作区干净"这句话是不完整的 —— 已经实测到
    # `src/syscall/syscall.cpp.bak` 就这么躺在树里（参见 t19 的记录）。
    # 变异实验本身要求"cp 备份 + cmp 还原"，所以备份文件出现在树里是常态 ——
    # 必须有一条机械的检查，否则每次都要靠人记得删。
    print("  -- K6：源码树不得留 *.bak / *.orig / *.rej / *~ / *.swp / *.tmp（变异备份）--")
    stray_pat = ("*.bak", "*.orig", "*.rej", "*~", "*.swp", "*.tmp")
    stray: list[str] = []
    for pat in stray_pat:
        for d in ("src", "include", "user", "tools", "verify", "test", "docs"):
            p = ROOT / d
            if p.is_dir():
                stray.extend(str(f.relative_to(ROOT)) for f in p.rglob(pat) if f.is_file())
    if stray:
        for s in sorted(stray):
            print(f"     ✗ {s}")
        failures.append(f"K6：源码树里有 {len(stray)} 个残留备份文件")
    else:
        print("     ✓ 无残留备份文件（含被 .gitignore 挡住的那些）")

    # ---------- 结论 ----------
    print()
    if failures:
        print("  ✗ 门禁未通过：")
        for x in failures:
            print(f"       · {x}")
        return 1
    print("  ✓ 门禁通过")
    print()
    print("  ⚠️ 以下三项**尚未实现**（需要 AST，不是关键词）：")
    print("       · F1 的调用图（间接调用 arch:: 查不出）")
    print("       · F4 的完整判定（成员变量、嵌套作用域）")
    print("       · F11 的函数长度与嵌套深度（clang-tidy 未接入）")
    return 0


if __name__ == "__main__":
    sys.exit(main())
