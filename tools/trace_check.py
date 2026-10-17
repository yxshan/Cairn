#!/usr/bin/env python3
"""L3 的源码级门禁：守四条"形状契约"，每条都能被一次注入打红。

为什么需要它：L3 的两条通路（环形缓冲与 emerg_wr）都写在注释里当契约，
但注释不会失败。这个脚本把其中能机械判的四条变成会失败的检查：

  Q1 崩溃路径不碰 virtqueue：trace 的两个源文件里不得出现队列寄存器、描述符、
     avail/used 环的任何记号。依据是 virtio 规范自己把 emerg_wr 的存在理由
     写成"灾难性故障（例如 virtio ring 损坏）"。
  Q2 先 emerg_wr 再 console：src/lib/console.cpp 的 panic 里，机器可读 sink 的
     调用必须排在第一条控制台输出之前。
  Q3 记录里不放字符串：src/dev/trace.cpp 的 event 函数体内不得调用任何格式化
     或控制台输出（kprintf / puts / console_write）。
  Q4 事件记录的形状：include/kernel/dev/core_trace.hpp 的 Trace_rec 必须恰好是
     4 个 32 位字段，不含字符数组、不含指针。

解码器的行为自检不在这里，而在 tools/trace_dump.py 的 --selftest（同一份解码
代码既要被用，也要能被证伪）。
"""

# 文件级说明（标签写在 # 注释里，与本仓库其余文件的约定一致）。
#
# @brief L3 的源码级门禁：队列禁令、输出顺序、记录里无字符串、记录形状。
# @resp   剥掉注释与字面量之后按记号扫描两个 trace 源文件；按花括号配对取出
#         panic 与 event 的函数体做顺序与形状判定。
# @nonresp 不启动 QEMU、不解码 dump（那是 tools/trace_dump.py 的事）、
#         不判断事件内容对不对。
# @onfail 任一条不成立就打印逐条原因并非零退出；不降级为警告、不静默跳过。
# @see docs/v1/检查系统-L3L2.md

from __future__ import annotations

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

TRACE_SOURCES = ("src/dev/trace.cpp", "src/dev/core_trace.cpp")
CORE_HEADER = "include/kernel/dev/core_trace.hpp"
CONSOLE_SOURCE = "src/lib/console.cpp"

# virtqueue 与设备 status 的记号：崩溃路径与正常事件出口都不该碰它们。
QUEUE_TOKENS = (
    "queue_sel", "queue_num", "queue_ready", "queue_notify",
    "qdesc", "qavail", "qused", "avail_ring", "used_ring",
    "0x030", "0x034", "0x038", "0x044", "0x050", "0x070",
    "0x080", "0x084", "0x090", "0x094", "0x0a0", "0x0a4",
)


def strip_comments_and_literals(src: str) -> str:
    """剥掉注释与字符串字面量，保留换行以维持行号（与 tools/gates.py 同口径）。"""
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


def function_body(src: str, signature_re: str) -> str | None:
    """按签名正则找到函数，返回从 `{` 到配对 `}` 之间的函数体。"""
    m = re.search(signature_re, src)
    if not m:
        return None
    start = src.find("{", m.end())
    if start < 0:
        return None
    depth = 0
    for i in range(start, len(src)):
        if src[i] == "{":
            depth += 1
        elif src[i] == "}":
            depth -= 1
            if depth == 0:
                return src[start + 1:i]
    return None


def check_no_queue() -> list[str]:
    """Q1：trace 的两个源文件里不得出现 virtqueue 与 status 的记号。"""
    failures = []
    for rel in TRACE_SOURCES:
        text = strip_comments_and_literals((ROOT / rel).read_text(encoding="utf-8"))
        for tok in QUEUE_TOKENS:
            if tok in text:
                failures.append(f"Q1：{rel} 出现了 {tok}（崩溃路径与事件出口都不得碰队列/status）")
    return failures


def strip_line_comments(src: str) -> str:
    """去掉 `//` 行注释，但保留字符串字面量与行结构（Q2 必须看得见 puts 的字面量）。

    ★ 只跟踪双引号、不跟踪字符字面量：本仓库有 1'000'000 这类【数字分隔符】，
      把撇号当"字符字面量开头"会让解析跑飞（此前实测报出海量假差异）。
      本文件的判据不依赖单引号内容，这个取舍是安全的。
    """
    out = []
    for line in src.split("\n"):
        buf, in_str, i = [], False, 0
        while i < len(line):
            c = line[i]
            if in_str:
                buf.append(c)
                if c == "\\" and i + 1 < len(line):
                    buf.append(line[i + 1]); i += 2; continue
                if c == '"':
                    in_str = False
                i += 1; continue
            if c == '"':
                in_str = True; buf.append(c); i += 1; continue
            if c == "/" and i + 1 < len(line) and line[i + 1] == "/":
                break
            buf.append(c); i += 1
        out.append("".join(buf))
    return "\n".join(out)


def check_order() -> list[str]:
    """Q2：panic 里机器可读 sink 必须排在第一条控制台输出之前。"""
    text = strip_line_comments((ROOT / CONSOLE_SOURCE).read_text(encoding="utf-8"))
    body = function_body(text, r"\bvoid\s+panic\s*\(\s*const\s+char\s*\*\s*\w+\s*\)")
    if body is None:
        return [f"Q2：{CONSOLE_SOURCE} 里找不到 panic 的函数体（改名了？请同步本脚本）"]
    sink = body.find("g_panic_sink()")   # 要【调用形式】：一条提到它的注释不算出口
    console = body.find('puts("PANIC: ")')
    if sink < 0:
        return ["Q2：panic 里没有调用 g_panic_sink（机器可读出口丢了）"]
    if console < 0:
        return ['Q2：panic 里找不到 puts("PANIC: ")（判据位置变了，请同步本脚本）']
    if sink > console:
        return [f"Q2：{CONSOLE_SOURCE} 的 panic 把控制台输出排在 emerg_wr 之前"
                "（顺序契约：先机器读的那份，再人看的那份）"]
    return []


def check_no_strings() -> list[str]:
    """Q3：event 的函数体里不得出现格式化 / 控制台输出。"""
    text = strip_comments_and_literals((ROOT / "src/dev/trace.cpp").read_text(encoding="utf-8"))
    body = function_body(text, r"\bvoid\s+event\s*\(")
    if body is None:
        return ["Q3：src/dev/trace.cpp 里找不到 event 的函数体（改名了？请同步本脚本）"]
    for fn in ("kprintf", "puts", "console_write", "to_dec", "to_hex"):
        if fn in body:
            return [f"Q3：event 里调用了 {fn}（记录必须是纯数值，字符串只放宿主侧）"]
    return []


def check_record_shape() -> list[str]:
    """Q4：Trace_rec 必须恰好 4 个 32 位字段，不含字符数组与指针。"""
    text = (ROOT / CORE_HEADER).read_text(encoding="utf-8")
    m = re.search(r"struct\s+Trace_rec\s*\{", text)
    if not m:
        return [f"Q4：{CORE_HEADER} 里找不到 struct Trace_rec"]
    end = text.find("};", m.end())
    body = text[m.end():end]
    fields = [ln.strip() for ln in body.split("\n")
              if ln.strip() and not ln.strip().startswith("//")]
    if len(fields) != 4:
        return [f"Q4：Trace_rec 有 {len(fields)} 个字段，契约是 4 个（id/a/b/ts_lo）"]
    for ln in fields:
        if "lib::u32" not in ln:
            return [f"Q4：Trace_rec 的字段不是 32 位：{ln}"]
        if "[" in ln or "*" in ln or "char" in ln:
            return [f"Q4：Trace_rec 的字段带了数组/指针/字符：{ln}"]
    return []


def main() -> int:
    failures = (
        check_no_queue()
        + check_order()
        + check_no_strings()
        + check_record_shape()
    )
    print("  -- L3 源码级门禁（四条形状契约）--")
    for name, fn in (("Q1 崩溃路径不碰队列", check_no_queue),
                     ("Q2 先 emerg_wr 再 console", check_order),
                     ("Q3 记录里不放字符串", check_no_strings),
                     ("Q4 事件记录 4 个 32 位字段", check_record_shape)):
        bad = fn()
        if not bad:
            print(f"     ok {name}")
    if failures:
        print()
        print("  x L3 门禁未通过：")
        for x in failures:
            print(f"     · {x}")
        return 1
    print("     ok 四条形状契约全部成立")
    return 0


if __name__ == "__main__":
    sys.exit(main())
