#!/bin/bash
# 实验四：宿主侧读内核内存的三条路径（全部实测）。
#   ① 冻结态（-S）gdbstub 读物理地址
#   ② 运行中 gdbstub 读（先看被拒的样子，再 ^C 后用内核 VA 读）
#   ③ QMP 的 memsave（虚拟地址）/ pmemsave（物理地址）落盘
# 产物写到脚本自己旁边的 logs/ 下，命令与输出一起存，便于复核。
set -u
REPO="$(cd "$(dirname "$0")/../../../.." && pwd)"
LOG="$(cd "$(dirname "$0")" && pwd)/logs"
OUT="$(dirname "$0")/gdbrsp.py"
PORT=12399
QEMU=qemu-system-riscv64
COMMON=(-machine virt -m 512M -display none -bios default
        -drive if=none,file="$REPO/build/disk.img",format=raw,id=hd0
        -device virtio-blk-device,drive=hd0 -global virtio-mmio.force-legacy=false
        -kernel "$REPO/build/kernel.bin")

# 符号地址取自 build/kernel.elf（这里先算一遍，写进日志）
echo "# 从 build/kernel.elf 取符号（VA）" > "$LOG/e4-symbols.txt"
riscv64-elf-objdump -t "$REPO/build/kernel.elf" \
  | grep -E "__initramfs_start|_ZN6kernel4arch12_GLOBAL__N_112g_trap_countE|_ZN6kernel3dev12_GLOBAL__N_15g_capE" \
  >> "$LOG/e4-symbols.txt"

# ---- ① 冻结态 ----
rm -f /tmp/e4-mon.sock
"$QEMU" "${COMMON[@]}" -serial file:/tmp/e4-frozen.log -S \
  -gdb tcp:127.0.0.1:$PORT -qmp unix:/tmp/e4-mon.sock,server,nowait \
  > /dev/null 2>&1 &
pid=$!
sleep 2
{
  echo "# ① 冻结态（-S，satp=0）gdbstub 读物理地址 0x802136f4（__initramfs_start 的 PA）"
  python3 "$OUT" rsp 127.0.0.1 $PORT 802136f4 20
} > "$LOG/e4a-gdbstub-frozen.txt" 2>&1
kill $pid 2>/dev/null; wait $pid 2>/dev/null

# ---- ② 运行中：一条连接里的完整时序 ----
rm -f /tmp/e4-mon.sock
"$QEMU" "${COMMON[@]}" -serial file:/tmp/e4-run.log \
  -gdb tcp:127.0.0.1:$PORT -qmp unix:/tmp/e4-mon.sock,server,nowait \
  > /dev/null 2>&1 &
pid=$!
sleep 5
{
  echo "# ② 运行中（未加 -S）一条连接：qSupported / 运行态读 / ^C / 打断后读（低地址 vs 内核 VA）"
  python3 "$(dirname "$0")/gdb-running.py"
} > "$LOG/e4b-gdbstub-running.txt" 2>&1

# ---- ③ QMP 落盘（memsave 虚拟 / pmemsave 物理）----
rm -f /tmp/e4-memsave.bin /tmp/e4-pmemsave.bin
{
  echo "# ③ QMP human-monitor-command：memsave（虚拟地址语义，用内核 VA）"
  python3 "$OUT" qmp /tmp/e4-mon.sock 'memsave 0xFFFFFFE08034F078 0x8 "/tmp/e4-memsave.bin"'
  echo "# ③ QMP human-monitor-command：pmemsave（物理地址语义，用 PA）"
  python3 "$OUT" qmp /tmp/e4-mon.sock 'pmemsave 0x8034F078 0x8 "/tmp/e4-pmemsave.bin"'
  echo "# 两个文件的内容（应相同：0x800 = 2048 个 512 B 扇区 = 1 MiB 磁盘）"
  xxd /tmp/e4-memsave.bin
  xxd /tmp/e4-pmemsave.bin
} > "$LOG/e4c-qmp-dump.txt" 2>&1
kill $pid 2>/dev/null; wait $pid 2>/dev/null

cat "$LOG/e4-symbols.txt"
echo '--- ① ---'
cat "$LOG/e4a-gdbstub-frozen.txt"
echo '--- ② ---'
cat "$LOG/e4b-gdbstub-running.txt"
echo '--- ③ ---'
cat "$LOG/e4c-qmp-dump.txt"
