#!/usr/bin/env python3
"""L3 宿主侧工具：在内核运行中 dump 结构化事件的静态缓冲，并按 16 字节记录解码。

三个用法：

    python3 tools/trace_dump.py --selftest
        解码器自检（不碰 QEMU）：合成一段已知记录，验证偏移、环绕与分帧。

    python3 tools/trace_dump.py --elf build/kernel.elf --qmp build/qmp.sock \\
        --raw build/trace-ring.bin --panic-raw build/trace-panic.bin --require-live
        经 QMP 的 pmemsave 读三个锚点（环 / 序号 / 崩溃记录），落盘并解码。

    python3 tools/trace_dump.py --stream build/trace.out
        解码 emerg_wr 的分帧流（每帧 20 字节：魔数 CART + 16 字节记录）。

为什么要 QMP 而不是让内核自己打印：宿主是唯一不受内核命运影响的一方。
内核一旦 panic 或卡死，事件流可能断，但静态缓冲还在内存里 ——
pmemsave 读的是物理内存，不需要客体配合（这是可行性研究里实测过的结论）。
"""

# 文件级说明（标签写在 # 注释里，与本仓库其余文件的约定一致）。
#
# @brief L3 的宿主侧：用 QMP 的 pmemsave 在内核运行中把环形缓冲与崩溃记录落盘，
#        按 16 字节记录解码；另解码 emerg_wr 的分帧流。
# @resp   解析 ELF 符号表拿到三个锚点的虚拟地址并换算成物理地址，经 QMP 读取；
#         解码事件记录、崩溃记录与分帧流；把原始字节写成文件作为证据；自检解码器。
# @nonresp 不改内核、不启动 QEMU、不判定事件内容"对不对" —— 它只按形状契约解码。
# @onfail 符号缺失、QMP 报错、长度不符、要求 live 时 seq 为 0：一律非零退出，
#         不降级为警告、不猜一个默认值。
# @see docs/v1/检查系统-L3L2.md

from __future__ import annotations

import argparse
import json
import socket
import struct
import sys
from pathlib import Path

# 直映射窗口的基址（include/kernel/arch/layout.hpp 的 arch::Direct_base）。
DIRECT_BASE = 0xFFFF_FFE0_0000_0000

REC_SIZE = 16          # 一条事件记录 16 字节（include/kernel/dev/core_trace.hpp）
RING_RECS = 512        # 环形缓冲 512 条
FRAME_MAGIC = b"CART"  # 分帧魔数的低 4 字节（Trace_frame_magic 的小端写法）
FRAME_BYTES = 20       # 魔数 4 字节 + 记录 16 字节
PANIC_SIZE = 80
PANIC_MAGIC = 0x5041_4E43

# 事件 ID 到名字的映射只放在宿主侧：内核里不存字符串。
EVENT_NAMES = {
    0: "None",
    1: "Boot",
    2: "Switch",
    3: "Fault",
    4: "Panic",
    5: "Syscall",
    6: "Timer",
}


def event_name(eid: int) -> str:
    """事件 ID 转名字；未知 ID 不猜，原样标出来。"""
    return EVENT_NAMES.get(eid, f"id={eid}?")


def parse_elf_symbols(path: Path) -> dict[str, tuple[int, int]]:
    """读 ELF64 的符号表，返回 名字 -> (虚拟地址, 大小)。

    为什么不用 nm：符号名是 C 链接的（宿主接口），但 nm 的输出格式随版本变化；
    这里只依赖 ELF 本身的布局（e_shoff / SHT_SYMTAB / strtab）。
    """
    data = path.read_bytes()
    if data[:4] != b"\x7fELF" or data[4] != 2 or data[5] != 1:
        raise SystemExit(f"  x {path} 不是 64 位小端 ELF，本工具只认这个形状")
    e_shoff = struct.unpack_from("<Q", data, 0x28)[0]
    e_shentsize = struct.unpack_from("<H", data, 0x3A)[0]
    e_shnum = struct.unpack_from("<H", data, 0x3C)[0]
    syms: dict[str, tuple[int, int]] = {}
    for i in range(e_shnum):
        off = e_shoff + i * e_shentsize
        sh_type = struct.unpack_from("<I", data, off + 4)[0]
        if sh_type not in (2, 11):        # SHT_SYMTAB / SHT_DYNSYM
            continue
        sh_offset = struct.unpack_from("<Q", data, off + 0x18)[0]
        sh_size = struct.unpack_from("<Q", data, off + 0x20)[0]
        sh_link = struct.unpack_from("<I", data, off + 0x28)[0]
        str_off = struct.unpack_from("<Q", data,
                                     e_shoff + sh_link * e_shentsize + 0x18)[0]
        for k in range(sh_size // 24):
            soff = sh_offset + k * 24
            st_name = struct.unpack_from("<I", data, soff)[0]
            st_value = struct.unpack_from("<Q", data, soff + 8)[0]
            st_size = struct.unpack_from("<Q", data, soff + 16)[0]
            if st_size == 0:
                continue
            end = data.index(b"\x00", str_off + st_name)
            name = data[str_off + st_name:end].decode("utf-8", "replace")
            syms[name] = (st_value, st_size)
    return syms


def pa_of(va: int) -> int:
    """内核虚拟地址换算成物理地址（直映射窗口，减一个基址）。"""
    if (va & ~0x0000_001F_FFFF_FFFF) != DIRECT_BASE:
        raise SystemExit(f"  x 0x{va:x} 不在直映射窗口里，本工具不猜别的映射")
    return va - DIRECT_BASE


class Qmp:
    """最小的 QMP 客户端：握手 + human-monitor-command。"""

    def __init__(self, path: str) -> None:
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.sock.settimeout(10.0)
        self.sock.connect(path)
        self.f = self.sock.makefile("rwb")
        self._read()                                  # 问候语
        self._cmd({"execute": "qmp_capabilities"})

    def _read(self) -> dict:
        while True:
            line = self.f.readline()
            if not line:
                raise SystemExit("  x QMP 连接断了")
            obj = json.loads(line)
            if "event" in obj:                        # 事件通知不是命令回复
                continue
            return obj

    def _cmd(self, obj: dict) -> dict:
        self.f.write(json.dumps(obj).encode() + b"\n")
        self.f.flush()
        return self._read()

    def pmemsave(self, pa: int, size: int, out: Path) -> bytes:
        """把物理内存的一段读进 out 并返回它的内容。"""
        # 文件名必须带引号：HMP 会把不带引号的路径当表达式求值。
        cmd = f'pmemsave 0x{pa:x} 0x{size:x} "{out}"'
        r = self._cmd({"execute": "human-monitor-command",
                       "arguments": {"command-line": cmd}})
        if "error" in r:
            raise SystemExit(f"  x pmemsave 失败：{r['error']}")
        data = out.read_bytes()
        if len(data) != size:
            raise SystemExit(f"  x {out} 只有 {len(data)} 字节，期望 {size}")
        return data


def decode_record(data: bytes, off: int) -> tuple[int, int, int, int]:
    """解码一条 16 字节记录，返回 (id, a, b, ts_lo)。"""
    return struct.unpack_from("<4I", data, off)


def ring_records(data: bytes, seq: int) -> list[tuple[int, int, int, int, int]]:
    """按 seq 把环形缓冲解成 (槽位, id, a, b, ts_lo) 的列表，最旧的在前。"""
    valid = min(seq, RING_RECS)
    oldest = 0 if seq <= RING_RECS else seq % RING_RECS
    out = []
    for k in range(valid):
        slot = (oldest + k) % RING_RECS
        eid, a, b, ts = decode_record(data, slot * REC_SIZE)
        out.append((slot, eid, a, b, ts))
    return out


def decode_stream(data: bytes) -> tuple[list[tuple[int, int, int, int]], list[bytes]]:
    """解码 emerg_wr 的分帧流，返回 (记录列表, 帧与帧之间的非帧字节段)。

    分帧是尽力而为的通路（规范只对 emerg_wr 说 SHOULD），所以这里逐帧校验魔数：
    对不上的字节作为"空档"原样交回，不把半个帧当成记录。崩溃路径的 ASCII 行
    就是这样落进空档里的 —— 把它打出来，读者能一眼看出那是 PANIC 行而不是坏帧。
    """
    out: list[tuple[int, int, int, int]] = []
    gaps: list[bytes] = []
    i = data.find(FRAME_MAGIC)
    if i > 0:
        gaps.append(data[:i])
    while i >= 0:
        if i + FRAME_BYTES > len(data):
            gaps.append(data[i:])
            break
        eid, a, b, ts = decode_record(data, i + 4)
        out.append((eid, a, b, ts))
        nxt = data.find(FRAME_MAGIC, i + FRAME_BYTES)
        if nxt < 0:
            gaps.append(data[i + FRAME_BYTES:])
        elif nxt > i + FRAME_BYTES:
            gaps.append(data[i + FRAME_BYTES:nxt])
        i = nxt
    return out, [g for g in gaps if g]


def print_records(recs: list[tuple[int, int, int, int, int]], limit: int) -> None:
    """打印最后 limit 条记录（最旧的在前）。"""
    print(f"  -- 事件（最后 {min(limit, len(recs))} 条，最旧的在前）--")
    for slot, eid, a, b, ts in recs[-limit:]:
        print(f"     slot={slot:<3} id={eid:<2} {event_name(eid):<7} "
              f"a=0x{a:<8x} b=0x{b:<8x} ts_lo=0x{ts:08x}")


def decode_panic(data: bytes) -> dict | None:
    """解码 80 字节的崩溃记录；魔数或版本不对时返回 None（不猜）。"""
    magic, version, scause, stval, sepc, sstatus, satp, pid, tid, hart, _pad, \
        trap_count, trace_seq = struct.unpack_from("<IIQQQQQIIIIQQ", data, 0)
    if magic != PANIC_MAGIC or version != 1:
        return None
    return {
        "magic": magic, "version": version, "scause": scause, "stval": stval,
        "sepc": sepc, "sstatus": sstatus, "satp": satp, "pid": pid, "tid": tid,
        "hart": hart, "trap_count": trap_count, "trace_seq": trace_seq,
    }


def dump_live(args: argparse.Namespace) -> int:
    """经 QMP 读锚点、落盘、解码。"""
    syms = parse_elf_symbols(Path(args.elf))
    need = {"dsh_trace_ring": RING_RECS * REC_SIZE,
            "dsh_trace_seq": 8,
            "dsh_trace_panic": PANIC_SIZE}
    for name, size in need.items():
        if name not in syms:
            raise SystemExit(f"  x ELF 里找不到符号 {name}（改名了？见 dev/trace.hpp 的警告）")
        va, sym_size = syms[name]
        if sym_size != size:
            raise SystemExit(f"  x 符号 {name} 大小 {sym_size}，期望 {size}")
        print(f"     {name:<16} va=0x{va:016x} pa=0x{pa_of(va):08x} size={sym_size}")

    qmp = Qmp(args.qmp)
    raw = Path(args.raw)
    seq = struct.unpack_from("<Q", qmp.pmemsave(pa_of(syms["dsh_trace_seq"][0]), 8,
                                                raw.with_suffix(".seq")))[0]
    ring = qmp.pmemsave(pa_of(syms["dsh_trace_ring"][0]), RING_RECS * REC_SIZE, raw)
    panic = qmp.pmemsave(pa_of(syms["dsh_trace_panic"][0]), PANIC_SIZE,
                         Path(args.panic_raw))

    print(f"  -- 环形缓冲（seq={seq}）--")
    print(f"     原始字节已落盘：{raw}（{len(ring)} 字节）")
    print(f"     前 32 字节：{ring[:32].hex()}")
    if seq == 0:
        print("     seq=0：这些槽位还是 .bss 的初值，内核一条事件都没写过")
        print("     （内核被 -S 冻结、或者事件通道还没初始化）")
        return 1 if args.require_live else 0

    recs = ring_records(ring, seq)
    hist: dict[int, int] = {}
    for _, eid, _, _, _ in recs:
        hist[eid] = hist.get(eid, 0) + 1
    print(f"     有效记录 {len(recs)} 条（缓冲容量 {RING_RECS} 条）；"
          f"绕圈 {'是' if seq > RING_RECS else '否'}")
    print("     直方图：" + "，".join(f"{event_name(k)}={v}" for k, v in sorted(hist.items())))
    print_records(recs, args.limit)

    print("  -- 崩溃记录 panic_rec --")
    p = decode_panic(panic)
    if p is None:
        print(f"     未崩溃（魔数不是 0x{PANIC_MAGIC:08x}）：原始字节 "
              f"{panic[:16].hex()}（前 16 字节，含默认魔数与版本的 .data 初值）")
    else:
        print(f"     magic=0x{p['magic']:08x} version={p['version']} "
              f"scause=0x{p['scause']:x} stval=0x{p['stval']:x}")
        print(f"     sepc=0x{p['sepc']:x} sstatus=0x{p['sstatus']:x} satp=0x{p['satp']:x}")
        print(f"     pid={p['pid']} tid={p['tid']} hart={p['hart']} "
              f"trap_count={p['trap_count']} trace_seq={p['trace_seq']}")
    return 0


def dump_stream(args: argparse.Namespace) -> int:
    """解码 emerg_wr 的分帧流。"""
    data = Path(args.stream).read_bytes()
    recs, gaps = decode_stream(data)
    skipped = sum(len(g) for g in gaps)
    print(f"  -- emerg_wr 分帧流：{args.stream}（{len(data)} 字节）--")
    print(f"     帧 {len(recs)} 条；帧外字节 {skipped} 字节"
          f"（{'一帧不差' if skipped == 0 else '逐段原样列出，不做猜测'}）")
    for g in gaps:
        if g:
            print(f"     帧外 {len(g):>3} 字节：{g!r}")
    if data[:FRAME_BYTES]:
        print(f"     第一帧原始字节：{data[:FRAME_BYTES].hex()}")
    flat = [(i, eid, a, b, ts) for i, (eid, a, b, ts) in enumerate(recs)]
    print_records(flat, args.limit)
    return 0


def selftest() -> int:
    """解码器自检：已知输入必须解出已知结果，形状一错就必须失败。"""
    failures = 0

    def check(what: str, got, want) -> None:
        nonlocal failures
        if got != want:
            print(f"  x {what}: got {got} want {want}")
            failures += 1
        else:
            print(f"  ok {what}")

    # 未绕圈：3 条记录，最旧的在前，槽位就是 0 1 2。
    ring = bytearray(RING_RECS * REC_SIZE)
    for k, (eid, a, b, ts) in enumerate([(1, 1, 1, 0x11), (2, 7, 3, 0x22),
                                         (4, 13, 2, 0x33)]):
        struct.pack_into("<4I", ring, k * REC_SIZE, eid, a, b, ts)
    recs = ring_records(bytes(ring), 3)
    check("未绕圈：条数", len(recs), 3)
    check("未绕圈：第一条", recs[0], (0, 1, 1, 1, 0x11))
    check("未绕圈：最后一条", recs[-1], (2, 4, 13, 2, 0x33))

    # 绕圈：seq = RING_RECS + 1 时最旧的一条在 1 号槽位，0 号是刚被覆盖的新记录。
    ring2 = bytearray(RING_RECS * REC_SIZE)
    struct.pack_into("<4I", ring2, 0 * REC_SIZE, 9, 0, 0, 0x44)
    struct.pack_into("<4I", ring2, 1 * REC_SIZE, 8, 0, 0, 0x55)
    recs2 = ring_records(bytes(ring2), RING_RECS + 1)
    check("绕圈：条数", len(recs2), RING_RECS)
    check("绕圈：最旧在槽位 1", recs2[0][:2], (1, 8))
    check("绕圈：最后一条是槽位 0", recs2[-1][:2], (0, 9))

    # 分帧流：两帧之间夹一段非帧字节（崩溃路径的 ASCII 行就是这样）。
    frame = FRAME_MAGIC + struct.pack("<4I", 2, 5, 6, 0x77)
    stream = frame + b"PANIC scause=0x2\n" + frame
    got, gaps = decode_stream(stream)
    check("分帧：帧数", len(got), 2)
    check("分帧：记录", got[0], (2, 5, 6, 0x77))
    check("分帧：帧外是那条 ASCII 行", gaps, [b"PANIC scause=0x2\n"])

    # 零字节必须留在帧里：QEMU 的 emerg_wr 会把"写入值恰好为 0"当空操作，
    # 内核因此把每个字节或上 0x100 再写，解出来的记录里的 0 要原样保留。
    zero_frame = FRAME_MAGIC + struct.pack("<4I", 1, 0, 0, 0)
    got0, _ = decode_stream(zero_frame)
    check("分帧：零字节保留", got0[0], (1, 0, 0, 0))

    # 崩溃记录：默认魔数与版本必须能被认出来；少一个字段就必须解不出来。
    panic = struct.pack("<IIQQQQQIIIIQQ", PANIC_MAGIC, 1, 0xF, 0x1000, 0x80200000,
                        0x122, 0x8000000000000000, 3, 4, 0, 0, 99, 7)
    p = decode_panic(panic)
    check("崩溃记录：可解码", p is not None, True)
    check("崩溃记录：scause", p["scause"], 0xF)
    check("崩溃记录：pid/tid", (p["pid"], p["tid"]), (3, 4))
    check("崩溃记录：trap_count", p["trap_count"], 99)
    bad = bytearray(panic)
    struct.pack_into("<I", bad, 0, 0)
    check("崩溃记录：魔数不对返回 None", decode_panic(bytes(bad)), None)

    print(f"  {'解码器自检通过' if failures == 0 else '解码器自检失败'}"
          f"（{failures} 项不成立）")
    return 1 if failures else 0


def main() -> int:
    ap = argparse.ArgumentParser(description="L3 宿主侧 dump 与解码")
    ap.add_argument("--elf", help="build/kernel.elf（查三个锚点的符号）")
    ap.add_argument("--qmp", help="QMP 的 unix socket 路径")
    ap.add_argument("--raw", default="build/trace-ring.bin", help="环形缓冲的落盘路径")
    ap.add_argument("--panic-raw", default="build/trace-panic.bin", help="崩溃记录的落盘路径")
    ap.add_argument("--stream", help="解码 emerg_wr 分帧流（例如 build/trace.out）")
    ap.add_argument("--limit", type=int, default=12, help="打印最后几条事件")
    ap.add_argument("--require-live", action="store_true",
                    help="seq 为 0（缓冲还是 .bss 初值）时以非零退出")
    ap.add_argument("--selftest", action="store_true", help="只跑解码器自检")
    args = ap.parse_args()

    if args.selftest:
        return selftest()
    if args.stream:
        return dump_stream(args)
    if not args.elf or not args.qmp:
        ap.error("要么 --selftest，要么给 --elf 与 --qmp，要么给 --stream")
    return dump_live(args)


if __name__ == "__main__":
    sys.exit(main())
