#!/usr/bin/env python3
"""变异实验的机械化 harness：把"变异体真的进了二进制"变成一条**可失败的判据**。

为什么需要它（一手教训，写进契约里过）：macOS 自带的 GNU make 3.81 **只按秒**比较
时间戳。变异补丁与上一次构建落在同一秒时，`make` 会说 `Nothing to be done for 'all'`，
于是变异体根本没进二进制，而门禁全绿 —— 那就是一次**假绿**。第一版 harness 因此
产出过三趟假绿（`kernel.bin` 的 sha 与基线逐字相同）。

所以本脚本每次跑变异都必须过下面这道指纹闸门：

    起点 sha 必须等于基线指纹  ->  变异后 sha 必须**不等于**起点 sha  ->  还原后 sha 必须逐字回到基线

第二句就是那道闸门：sha 没变说明变异没生效，脚本立刻报错退出（而不是把"全绿"当结论）。

用法：
    python3 tools/mutate.py --file src/x.cpp --sed 's|A|B|' [--sed '...'] \\
                            --cmd 'make test-l2 RUNSECS=30'
    python3 tools/mutate.py --file src/x.cpp --sed 's|A|B|' --demo-no-relink
                              # 只为验证指纹闸门本身：故意制造"不重链"，看它报不报错
"""

# 文件级说明（标签写在 # 注释里，与本仓库其余文件的约定一致）。
#
# @brief 变异实验的机械化 harness：把「变异体真的进了二进制」变成一条可失败的判据。
# @resp   备份源码、应用 sed 补丁、按 Makefile 的口径算出该删哪个对象文件以强制重建、
#         然后用 sha256 三段比对（基线 / 变异后 / 还原后）来判定变异是否真的生效。
# @nonresp 不生成变异方案、不判断哪个门禁该绿该红（那由 --cmd 指定的配方决定），
#         也不改门禁本身。
# @onfail 源文件或 kernel.bin 缺失返回 2，补丁或构建失败返回 3，
#         指纹闸门没过（变异没进二进制）返回 4，还原后指纹不符返回 5。
#         任何异常路径都先把备份拷回源码再退出，不留变异后的源码。

from __future__ import annotations

import argparse
import hashlib
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
KERNEL_BIN = ROOT / "build" / "kernel.bin"


def sha(path: Path) -> str:
    """文件的 sha256；不存在则返回空串。"""
    if not path.exists():
        return ""
    return hashlib.sha256(path.read_bytes()).hexdigest()


def run(cmd: str, check: bool = False) -> int:
    """跑一条命令，返回退出码（输出直通，便于留原始日志）。"""
    print(f"  $ {cmd}", flush=True)
    rc = subprocess.run(cmd, shell=True, cwd=ROOT).returncode
    if check and rc != 0:
        print(f"  ! 命令非 0：{cmd} -> {rc}")
        sys.exit(3)
    return rc


def obj_of(src: str) -> Path:
    """由源码路径推出对象路径，口径必须与 Makefile 完全一致。

    三条不同的规则（一手核对过 Makefile 的实际命令行）：

        src/vm/address_space.cpp -> build/vm/address_space.cpp.o
        user/init.cpp            -> build/user_init.o
        其它                      -> build/<name>.o

    第一版把 `src/` 前缀留下了，算成 `build/src/vm/...o` —— 那个文件不存在，于是
    "强制重编译"这一列是**空的**：变异能不能生效全看时钟走没走过一秒。
    这正是本脚本要消除的假绿来源，所以这里必须准。"""
    p = Path(src)
    if p.parts and p.parts[0] == "src":
        return ROOT / "build" / Path(*p.parts[1:]).with_name(p.name + ".o")
    if p.parts and p.parts[0] == "user":
        return ROOT / "build" / ("user_" + p.stem + ".o")
    return ROOT / "build" / (p.name + ".o")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--file", required=True, help="要变异的源码文件（工作区相对路径）")
    ap.add_argument("--sed", action="append", default=[],
                    help="变异补丁：sed 表达式，可多次给（按序应用）")
    ap.add_argument("--cmd", default="make test-l2 RUNSECS=30", help="判红用的配方")
    ap.add_argument("--demo-no-relink", action="store_true",
                    help="只验证指纹闸门：故意不强制重编译，制造一次“变异没进二进制”")
    args = ap.parse_args()

    src = ROOT / args.file
    if not src.exists():
        print(f"! 源文件不存在：{args.file}")
        return 2

    baseline = sha(KERNEL_BIN)
    print(f"基线指纹（变异前 kernel.bin sha） = {baseline[:16]}…")
    if not baseline:
        print("! 没有 build/kernel.bin —— 先 make")
        return 2

    with tempfile.NamedTemporaryFile("wb", delete=False, suffix=".bak") as f:
        f.write(src.read_bytes())
        backup = Path(f.name)
    print(f"备份到 {backup}")

    rc_result = 0
    try:
        # ---- 1. 应用补丁 ----
        for expr in args.sed:
            rc = subprocess.run(["sed", "-i", "", expr, str(src)], cwd=ROOT).returncode
            if rc != 0:
                print(f"! sed 失败：{expr}")
                return 3
        print("补丁已应用；差异如下：")
        run(f"diff -u {backup} {args.file} | head -40")

        # ---- 2. 强制重建（这一步是修“秒级时间戳”的正解）----
        obj = obj_of(args.file)
        if args.demo_no_relink:
            # 把源码的 mtime 退回到与对象文件相同 —— 确定性地复现“make 认为它是最新的”。
            if obj.exists():
                run(f"touch -r {obj} {args.file}")
            print("  （demo：故意不删对象文件，制造一次不重链）")
        else:
            for p in (obj, ROOT / "build" / "kernel.elf", KERNEL_BIN):
                if p.exists():
                    p.unlink()
        build_rc = run("make", check=False)
        if build_rc != 0:
            print(f"! 构建失败（{build_rc}）—— 不静默继续")
            rc_result = 3

        # ---- 3. 指纹闸门：变异必须真的改变二进制 ----
        if rc_result == 0:
            mutated = sha(KERNEL_BIN)
            print(f"变异后指纹 = {mutated[:16]}…")
            if mutated == baseline:
                print("✗ 变异未生效：kernel.bin 的 sha 与基线逐字相同 "
                      "（典型原因：秒级时间戳导致没有重编译/重链）。拒绝把“全绿”当结论。")
                rc_result = 4
            else:
                print("✓ 指纹闸门通过：变异体确实进了二进制")
                gate_rc = run(args.cmd)
                print(f"配方退出码 = {gate_rc}（非 0 才算红）")
    finally:
        shutil.copyfile(backup, src)
        os.unlink(backup)

    # ---- 4. 还原：重建并核对指纹 ----
    run("make > /dev/null 2>&1")
    restored = sha(KERNEL_BIN)
    print(f"还原后指纹 = {restored[:16]}…")
    if restored != baseline:
        print("✗ 还原后指纹与基线不符 —— 源码或构建有残留")
        return 5
    print("✓ 还原后指纹逐字回到基线")
    return rc_result


if __name__ == "__main__":
    sys.exit(main())
