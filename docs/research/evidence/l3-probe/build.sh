#!/bin/bash
# 编译 L3 可行性探针核。产物落在 build/probe/（构建目录，不进源码树）。
# 与内核自己的编译旗标同源：同一套 Homebrew LLVM + GNU riscv64-elf-ld（参见 Makefile 的注释）。
set -eu
REPO="$(cd "$(dirname "$0")/../../../.." && pwd)"
LLVM_DIR=/opt/homebrew/opt/llvm/bin
OUT="$REPO/build/probe"
mkdir -p "$OUT"

"$LLVM_DIR/clang" --target=riscv64-unknown-elf -march=rv64gc -mabi=lp64 \
  -mcmodel=medany -mno-relax -ffreestanding -nostdlib -nostdinc -O1 -g \
  -Wall -Wextra -Werror \
  -c "$REPO/docs/research/evidence/l3-probe/probe.c" -o "$OUT/probe_c.o"
"$LLVM_DIR/clang" --target=riscv64-unknown-elf -march=rv64gc -mabi=lp64 \
  -mcmodel=medany -mno-relax -ffreestanding -nostdlib -nostdinc \
  -c "$REPO/docs/research/evidence/l3-probe/probe_start.S" -o "$OUT/probe_start.o"

riscv64-elf-ld --no-relax -T "$REPO/docs/research/evidence/l3-probe/probe.ld" -e _start \
  -o "$OUT/probe.elf" "$OUT/probe_start.o" "$OUT/probe_c.o"
riscv64-elf-objcopy -O binary "$OUT/probe.elf" "$OUT/probe.bin"
ls -l "$OUT/probe.bin"
riscv64-elf-objdump -d "$OUT/probe.elf" | head -8

# 变体：把"第二串口存在性"那段打开（它会触发 load access fault 并复位机器，
# 所以不放进主探针，免得复位后的重复启动淹没前面的证据）。
"$LLVM_DIR/clang" --target=riscv64-unknown-elf -march=rv64gc -mabi=lp64 \
  -mcmodel=medany -mno-relax -ffreestanding -nostdlib -nostdinc -O1 -g \
  -Wall -Wextra -Werror -DPROBE_UART1 \
  -c "$REPO/docs/research/evidence/l3-probe/probe.c" -o "$OUT/probe_uart1_c.o"
riscv64-elf-ld --no-relax -T "$REPO/docs/research/evidence/l3-probe/probe.ld" -e _start \
  -o "$OUT/probe_uart1.elf" "$OUT/probe_start.o" "$OUT/probe_uart1_c.o"
riscv64-elf-objcopy -O binary "$OUT/probe_uart1.elf" "$OUT/probe_uart1.bin"
ls -l "$OUT/probe_uart1.bin"
