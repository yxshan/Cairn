#!/usr/bin/env python3
"""★ t14（verifier）：**门禁双向体检** —— 从 Makefile 的 `test-l2` 配方里抽出全部门禁条件，
在给定的一份启动日志上逐条验证两件事：

  (a) **绿**：条件在当前日志上成立（否则门禁是"永远红"的坏门禁）；
  (b) **可红**：用**同一个匹配器**（`grep -v`，保持 BRE 语义 —— 门禁用的是 `grep -q`）
      把匹配到的行删掉之后，条件必须不再成立（否则门禁是"永远绿"的空转门禁）。

为什么要自己写一份：t13 的 `build/t13-gate-audit.py` 放在 `build/` 里 —— 那是
`.gitignore` 的构建目录，而且 `make clean` 会把它删掉 ⇒ **不可复跑**。本脚本放在
`verify/v14/`（入库位置），任何一轮都能重跑。

用法：python3 verify/v14/t14_gate_audit.py <启动日志>
"""
import re
import subprocess
import sys

MAKEFILE = "Makefile"


def extract_gates(makefile_text):
    """返回 [(kind, pattern, target, raw_line)]。kind ∈ {'grep','count0'}；
    target ∈ {'run','run2'} —— 门禁自己指定了看哪一份日志。"""
    gates = []
    for ln in makefile_text.splitlines():
        # grep -q '串' $(BUILD)/run.log   /   grep -qE '串' $(BUILD)/run.log
        m = re.search(r"grep -qE? '([^']+)' \$\(BUILD\)/(run2?)\.log", ln)
        if m:
            gates.append(("grep", m.group(1), m.group(2) or "run", ln.strip()))
            continue
        # [ "$$(grep -c PANIC $(BUILD)/run.log)" = "0" ]
        m = re.search(r'grep -c (\S+) \$\(BUILD\)/(run2?)\.log', ln)
        if m:
            gates.append(("count0", m.group(1), m.group(2) or "run", ln.strip()))
    # 去重（同一条件可能被多行引用），保持出现顺序
    seen = set()
    out = []
    for g in gates:
        if g[:3] not in seen:
            seen.add(g[:3])
            out.append(g)
    return out


def grep_in(pattern, path):
    """与门禁同一个匹配器（BRE）。"""
    return subprocess.run(["grep", "-q", pattern, path]).returncode == 0


def main():
    if len(sys.argv) < 2 or len(sys.argv) > 3:
        print(__doc__)
        return 2
    logs = {"run": sys.argv[1]}
    if len(sys.argv) == 3:
        logs["run2"] = sys.argv[2]
    gates = extract_gates(open(MAKEFILE).read())
    tmp = "/tmp/t14_gate_audit_probe.log"

    green_ok = []
    green_bad = []
    red_ok = []
    red_bad = []
    skipped = []
    for kind, pat, target, raw in gates:
        log = logs.get(target)
        if log is None:                      # 没有第二趟日志 ⇒ 如实登记为"没查"
            skipped.append((pat, raw))
            continue
        if kind == "grep":
            green = grep_in(pat, log)
            with open(tmp, "wb") as f:
                f.write(subprocess.run(["grep", "-v", pat, log],
                                       capture_output=True).stdout)
            red = not grep_in(pat, tmp)
        else:  # count0：要求日志里该模式出现 0 次
            n = int(subprocess.run(["grep", "-c", pat, log],
                                   capture_output=True).stdout or b"0")
            green = (n == 0)
            # "可红"：造一份出现 1 次的日志 ⇒ 条件必须失败
            with open(tmp, "w") as f:
                f.write(f"T14-AUDIT {pat}\n")
            n2 = int(subprocess.run(["grep", "-c", pat, tmp],
                                    capture_output=True).stdout or b"0")
            red = (n2 != 0)
        (green_ok if green else green_bad).append((pat, raw))
        (red_ok if red else red_bad).append((pat, raw))

    checked = len(gates) - len(skipped)
    print(f"门禁总数 = {len(gates)}（run.log {sum(1 for g in gates if g[2]=='run')} / "
          f"run2.log {sum(1 for g in gates if g[2]=='run2')}）；实查 {checked} 条")
    print(f"绿 = {len(green_ok)}/{checked}；删掉匹配行后可红 = {len(red_ok)}/{checked}"
          f"；跳过（没给对应日志）= {len(skipped)}")
    for pat, raw in green_bad:
        print(f"  ✗ 不绿: {pat}\n      {raw}")
    for pat, raw in red_bad:
        print(f"  ✗ 不可红: {pat}\n      {raw}")
    for pat, raw in skipped:
        print(f"  · 跳过（没有第二趟日志）: {pat}")
    return 0 if not green_bad and not red_bad else 1


if __name__ == "__main__":
    sys.exit(main())
