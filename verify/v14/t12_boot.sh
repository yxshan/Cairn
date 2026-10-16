#!/bin/bash
# ★ t12：跑一次**真实 /init** 的正常启动（不替换任何条目），日志落到 $1。
# 与 run.sh 的区别：run.sh 用变体 initramfs 跑探针；这个是"原样启动"，
# 用来观察 make test 那些门禁在**日志里**能不能变红。
set -euo pipefail
OUT="${1:?用法: t12_boot.sh <日志路径> [最长秒数]}"
MAX="${2:-150}"
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"; cd "$ROOT"
mkdir -p build/v14v docs/v1/t12-raw
IMG="build/v14v/t12disk_$(basename "$OUT" .log).img"
dd if=/dev/zero of="$IMG" bs=512 count=2048 2>/dev/null
: > "$OUT"
START=$(date +%s)
qemu-system-riscv64 -machine virt -m 512M -nographic -bios default \
  -kernel build/kernel.bin \
  -drive if=none,file="$IMG",format=raw,id=hd0 \
  -device virtio-blk-device,drive=hd0 -global virtio-mmio.force-legacy=false \
  > "$OUT" 2>&1 &
PID=$!
for _ in $(seq 1 "$MAX"); do
  grep -qE 'V0 reached|PANIC' "$OUT" 2>/dev/null && break
  sleep 1
done
kill $PID 2>/dev/null || true
wait $PID 2>/dev/null || true
echo "  · 启动耗时 $(( $(date +%s) - START ))s；日志 $OUT（$(wc -l < "$OUT" | tr -d ' ') 行）"
grep -nE 'PANIC|V0 reached|EXCEPTION' "$OUT" | head -4 || true
