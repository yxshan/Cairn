#!/usr/bin/env python3
"""t4 独立实验 1：运行中 dump + 事件速率（不用 tools/ 下的任何代码）。

起 QEMU（QMP + trace chardev），在 t≈3.2s / 6.0s / 12s 各 pmemsave 一次 seq，
12s 时把环与 panic_rec 取走；记录 V0 reached 的时刻；然后杀进程。
"""
import json
import os
import socket
import struct
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, "/private/tmp")
import t4_indep as ind  # 自己的 ELF 解析 / QMP / 解码

ROOT = sys.argv[1]                       # 干净副本目录
OUT = Path(sys.argv[2])
DISK = Path(sys.argv[3])
OUT.mkdir(parents=True, exist_ok=True)
KERNEL = ROOT + "/build/kernel.elf"
BIN = ROOT + "/build/kernel.bin"

qmp_path = str(OUT / "qmp.sock")
trace_out = str(OUT / "trace.out")
runlog = str(OUT / "run.log")
for p in (qmp_path, trace_out, runlog):
    try:
        os.remove(p)
    except FileNotFoundError:
        pass

cmd = ["qemu-system-riscv64", "-machine", "virt", "-m", "512M", "-nographic",
       "-bios", "default", "-kernel", BIN,
       "-drive", f"if=none,file={DISK},format=raw,id=hd0",
       "-device", "virtio-blk-device,drive=hd0",
       "-global", "virtio-mmio.force-legacy=false",
       "-chardev", f"file,id=trace,path={trace_out}",
       "-device", "virtio-serial-device", "-device", "virtconsole,chardev=trace",
       "-qmp", f"unix:{qmp_path},server=on,wait=off"]
log = open(runlog, "wb")
t0 = time.time()
p = subprocess.Popen(cmd, stdout=log, stderr=log)

syms = ind.elf_symbols(Path(KERNEL))
seq_pa = ind.pa(syms["dsh_trace_seq"][0])
ring_pa = ind.pa(syms["dsh_trace_ring"][0])
panic_pa = ind.pa(syms["dsh_trace_panic"][0])
print(f"  elf: {KERNEL}")
print(f"  dsh_trace_seq   va=0x{syms['dsh_trace_seq'][0]:016x} pa=0x{seq_pa:x} size={syms['dsh_trace_seq'][1]}")
print(f"  dsh_trace_ring  va=0x{syms['dsh_trace_ring'][0]:016x} pa=0x{ring_pa:x} size={syms['dsh_trace_ring'][1]}")
print(f"  dsh_trace_panic va=0x{syms['dsh_trace_panic'][0]:016x} pa=0x{panic_pa:x} size={syms['dsh_trace_panic'][1]}")

while not os.path.exists(qmp_path):
    time.sleep(0.05)

marks = []
v0 = None
samples = (3.2, 6.0, 12.0)
q = ind.Qmp(qmp_path)
try:
    for t in samples:
        while time.time() - t0 < t:
            time.sleep(0.1)
            if v0 is None:
                try:
                    if b"V0 reached" in Path(runlog).read_bytes():
                        v0 = round(time.time() - t0, 2)
                except FileNotFoundError:
                    pass
        seq = struct.unpack("<Q", q.pmemsave(seq_pa, 8, OUT / f"seq-{t}.bin"))[0]
        marks.append((round(time.time() - t0, 2), seq))
        print(f"  t={marks[-1][0]}s seq={seq}")
    ring = q.pmemsave(ring_pa, 512 * 16, OUT / "ring.bin")
    pan = q.pmemsave(panic_pa, 80, OUT / "panic.bin")
finally:
    p.kill()
    p.wait()
    log.close()

print(f"  V0 reached at {v0}s")
print(f"  marks={marks}")
if len(marks) >= 2:
    dt = marks[1][0] - marks[0][0]
    dn = marks[1][1] - marks[0][1]
    rate = dn / dt if dt else 0
    print(f"  速率 {marks[0][1]}→{marks[1][1]}：Δn={dn} Δt={dt:.2f}s ⇒ {rate:.0f} 事件/s")
    print(f"  512 条覆盖 {512 / rate * 1000:.1f} ms（按该速率）") if rate else None
print(f"  ring 前 32B: {ring[:32].hex()}")
magic, ver, *rest = struct.unpack("<IIQQQQQIIIIQQ", pan)
print(f"  panic_rec: magic=0x{magic:08x} ver={ver} scause=0x{rest[0]:x} satp=0x{rest[4]:x} "
      f"pid={rest[6]} tid={rest[7]} hart={rest[8]} trap_count={rest[9]} trace_seq={rest[10]}")
print(f"  trace.out bytes={os.path.getsize(trace_out)}")
print(f"  run.log V0={'V0 reached' in Path(runlog).read_text(errors='replace')}")
