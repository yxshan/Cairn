#!/usr/bin/env python3
"""t4 的独立复核工具：不复用 tools/trace_dump.py 的任何代码。

用法：
  t4_indep.py dump  <elf> <qmp-sock> <outdir>            # QMP pmemsave 取三个锚点
  t4_indep.py decode <outdir> <stream-file> [--require-live]
  t4_indep.py frozen <elf> <outdir>                       # 读 -S 冻结时的 .bss 初值

自己实现：ELF64 符号表解析 / VM→PM 换算 / QMP 握手与 human-monitor-command /
16 B 记录解码 / 20 B 分帧流逐字节核对（每 20 字节一块，块首必须是 CART）。
"""
from __future__ import annotations

import json
import socket
import struct
import sys
from pathlib import Path

DBASE = 0xFFFF_FFE0_0000_0000
REC = 16
RECS = 512
MAGIC = b"CART"


def elf_symbols(path: Path) -> dict[str, tuple[int, int]]:
    d = path.read_bytes()
    assert d[:4] == b"\x7fELF" and d[4] == 2 and d[5] == 1, "not elf64-le"
    shoff = struct.unpack_from("<Q", d, 0x28)[0]
    shentsize = struct.unpack_from("<H", d, 0x3A)[0]
    shnum = struct.unpack_from("<H", d, 0x3C)[0]
    out = {}
    for i in range(shnum):
        o = shoff + i * shentsize
        typ = struct.unpack_from("<I", d, o + 4)[0]
        if typ != 2:            # SHT_SYMTAB only
            continue
        off = struct.unpack_from("<Q", d, o + 0x18)[0]
        size = struct.unpack_from("<Q", d, o + 0x20)[0]
        link = struct.unpack_from("<I", d, o + 0x28)[0]
        stroff = struct.unpack_from("<Q", d, shoff + link * shentsize + 0x18)[0]
        for k in range(size // 24):
            s = off + k * 24
            nm = struct.unpack_from("<I", d, s)[0]
            val = struct.unpack_from("<Q", d, s + 8)[0]
            sz = struct.unpack_from("<Q", d, s + 16)[0]
            e = d.index(b"\x00", stroff + nm)
            out[d[stroff + nm:e].decode("utf-8", "replace")] = (val, sz)
    return out


def pa(va: int) -> int:
    if (va & ~0x0000_001F_FFFF_FFFF) != DBASE:
        raise SystemExit(f"  x 0x{va:x} 不在直映射窗口")
    return va - DBASE


class Qmp:
    def __init__(self, path: str):
        self.s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.s.settimeout(10)
        self.s.connect(path)
        self.f = self.s.makefile("rwb")
        self._rd()
        self._cmd({"execute": "qmp_capabilities"})

    def _rd(self):
        while True:
            ln = self.f.readline()
            if not ln:
                raise SystemExit("  x QMP 断了")
            obj = json.loads(ln)
            if "event" in obj:
                continue
            return obj

    def _cmd(self, obj):
        self.f.write(json.dumps(obj).encode() + b"\n")
        self.f.flush()
        return self._rd()

    def pmemsave(self, p: int, n: int, dest: Path) -> bytes:
        r = self._cmd({"execute": "human-monitor-command",
                       "arguments": {"command-line": f'pmemsave 0x{p:x} 0x{n:x} "{dest}"'}})
        if "error" in r:
            raise SystemExit(f"  x pmemsave: {r['error']}")
        b = dest.read_bytes()
        assert len(b) == n, f"短读 {len(b)} != {n}"
        return b


def cmd_dump(argv):
    elf, sock, outdir = Path(argv[0]), argv[1], Path(argv[2])
    outdir.mkdir(parents=True, exist_ok=True)
    syms = elf_symbols(elf)
    need = {"dsh_trace_ring": RECS * REC, "dsh_trace_seq": 8, "dsh_trace_panic": 80}
    for n, sz in need.items():
        assert n in syms, f"缺符号 {n}"
        assert syms[n][1] == sz, f"{n} 大小 {syms[n][1]} != {sz}"
        print(f"     {n:<16} va=0x{syms[n][0]:016x} pa=0x{pa(syms[n][0]):08x} size={syms[n][1]}")
    q = Qmp(sock)
    seqb = q.pmemsave(pa(syms["dsh_trace_seq"][0]), 8, outdir / "seq.bin")
    ring = q.pmemsave(pa(syms["dsh_trace_ring"][0]), RECS * REC, outdir / "ring.bin")
    pan = q.pmemsave(pa(syms["dsh_trace_panic"][0]), 80, outdir / "panic.bin")
    seq = struct.unpack("<Q", seqb)[0]
    print(f"  seq={seq}  ring_bytes={len(ring)}  panic_bytes={len(pan)}")
    (outdir / "seq.txt").write_text(str(seq) + "\n")
    return 0


def cmd_decode(argv):
    outdir = Path(argv[0])
    stream = Path(argv[1]) if len(argv) > 1 else None
    require_live = "--require-live" in argv
    seq = int((outdir / "seq.txt").read_text().strip())
    ring = (outdir / "ring.bin").read_bytes()
    pan = (outdir / "panic.bin").read_bytes()
    print(f"  [ring] seq={seq} bytes={len(ring)}")
    if seq == 0:
        print(f"  [ring] 前 32 字节：{ring[:32].hex()}")
        print("  [ring] seq=0：全是 .bss 的零，内核没写过事件")
        return 1 if require_live else 0
    valid = min(seq, RECS)
    oldest = 0 if seq <= RECS else seq % RECS
    hist = {}
    for k in range(valid):
        slot = (oldest + k) % RECS
        eid, a, b, ts = struct.unpack_from("<4I", ring, slot * REC)
        hist[eid] = hist.get(eid, 0) + 1
    print(f"  [ring] 有效 {valid} 条；直方图（id→条数）：{dict(sorted(hist.items()))}")
    # 最后 3 条原始记录，供与流对照
    for k in range(max(0, valid - 3), valid):
        slot = (oldest + k) % RECS
        eid, a, b, ts = struct.unpack_from("<4I", ring, slot * REC)
        print(f"  [ring] 末尾 slot={slot} id={eid} a={a} b={b} ts_lo=0x{ts:08x}")
    magic, ver, *rest = struct.unpack("<IIQQQQQIIIIQQ", pan)
    print(f"  [panic] magic=0x{magic:08x} version={ver} "
          f"{'有效' if (magic == 0x50414E43 and ver == 1) else '未崩溃/魔数不对'} "
          f"trace_seq={rest[-1]} satp=0x{rest[4]:x} pid={rest[6]} tid={rest[7]} hart={rest[8]}")

    if stream is None:
        return 0
    data = stream.read_bytes()
    n = len(data)
    print(f"  [stream] {stream}：{n} 字节")
    print(f"  [stream] 是否 {n} % 20 == 0：{n % 20 == 0}（{n} / 20 = {n // 20}）")
    frames = 0
    pos = 0
    while pos + 20 <= n and data[pos:pos + 4] == MAGIC:
        frames += 1
        pos += 20
    gap = n - pos
    print(f"  [stream] 从头逐 20 B 帧核对：{frames} 帧以 CART 开头并完整；其后剩 {gap} 字节非帧内容")
    if gap:
        print(f"  [stream] 帧外字节：{data[pos:]!r}")
    print(f"  [stream] 帧数 {frames} == ring.seq {seq} ? {frames == seq}")
    if frames:
        # 与环的最后一条对照：流里最后一帧 = 环里最后一条（同一个 event() 写的）
        last = data[(frames - 1) * 20:]
        eid, a, b, ts = struct.unpack_from("<4I", last, 4)
        slot = (oldest + valid - 1) % RECS
        reid, ra, rb, rts = struct.unpack_from("<4I", ring, slot * REC)
        print(f"  [stream] 最后一帧 id={eid} a={a} b={b} ts_lo=0x{ts:08x} "
              f"| 环末尾 id={reid} a={ra} b={rb} ts_lo=0x{rts:08x} "
              f"| 逐字段相同：{(eid, a, b, ts) == (reid, ra, rb, rts)}")
        first = data[:20]
        e0, a0, b0, t0 = struct.unpack_from("<4I", first, 4)
        r0 = struct.unpack_from("<4I", ring, 0)
        print(f"  [stream] 第一帧 id={e0} a={a0} b={b0} ts_lo=0x{t0:08x} "
              f"| 环 slot0 id={r0[0]} a={r0[1]} b={r0[2]} ts_lo=0x{r0[3]:08x}")
    return 0


def cmd_frozen(argv):
    outdir = Path(argv[1])
    outdir.mkdir(parents=True, exist_ok=True)
    elf = Path(argv[0])
    syms = elf_symbols(elf)
    q = Qmp(argv[2]) if len(argv) > 2 else None
    seqb = q.pmemsave(pa(syms["dsh_trace_seq"][0]), 8, outdir / "seq.bin")
    ring = q.pmemsave(pa(syms["dsh_trace_ring"][0]), RECS * REC, outdir / "ring.bin")
    seq = struct.unpack("<Q", seqb)[0]
    print(f"  frozen: seq={seq} ring_nonzero={sum(1 for x in ring if x)}")
    (outdir / "seq.txt").write_text(str(seq) + "\n")
    (outdir / "ring.bin").write_bytes(ring)
    (outdir / "panic.bin").write_bytes(q.pmemsave(pa(syms["dsh_trace_panic"][0]), 80,
                                                  outdir / "panic.bin"))
    return 0


def main():
    cmd = sys.argv[1]
    if cmd == "dump":
        return cmd_dump(sys.argv[2:])
    if cmd == "decode":
        return cmd_decode(sys.argv[2:])
    if cmd == "frozen":
        return cmd_frozen(sys.argv[2:])
    raise SystemExit("unknown cmd")


if __name__ == "__main__":
    sys.exit(main())
