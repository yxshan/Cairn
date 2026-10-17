#!/bin/bash
# 实验三：riscv64 上 semihosting 的可用性（三个用例，全部实测）。
#   ③-a 调用号放错寄存器（a7=4、a0=指针）→ QEMU 把它当成未知 SWI 并 abort
#   ③-b 调用号放 a0（QEMU 的约定）→ 输出到指定的 chardev
#   ③-c 不给 chardev → 输出到宿主 stderr；同时看 -serial file: 还剩不剩字节
set -u
REPO="$(cd "$(dirname "$0")/../../../.." && pwd)"
HERE="$(cd "$(dirname "$0")" && pwd)"
LOG="$HERE/logs"
OUT="$REPO/build/probe"
QEMU=qemu-system-riscv64

# ③-a：故意写错的二进制（把 a0 与 a7 对调），编译一版 bad 出来
"${LLVM_DIR:-/opt/homebrew/opt/llvm/bin}/clang" --target=riscv64-unknown-elf \
  -march=rv64gc -mabi=lp64 -mcmodel=medany -mno-relax -ffreestanding -nostdlib \
  -nostdinc -O1 -Wall -Wextra -Werror -DBAD_CALL \
  -c "$HERE/semi.c" -o "$OUT/semi_bad_c.o" 2>/dev/null || true
riscv64-elf-ld --no-relax -T "$HERE/probe.ld" -e _start \
  -o "$OUT/semi_bad.elf" "$OUT/probe_start.o" "$OUT/semi_bad_c.o" 2>/dev/null || true
riscv64-elf-objcopy -O binary "$OUT/semi_bad.elf" "$OUT/semi_bad.bin" 2>/dev/null || true

{
  echo "# ③-a 调用号放 a7（错）：QEMU 的 riscv 约定是从 a0 取调用号"
  echo "\$ $QEMU -machine virt -m 512M -display none -bios default -serial file:/tmp/e3a.log -semihosting -kernel $OUT/semi_bad.bin"
  "$QEMU" -machine virt -m 512M -display none -bios default -serial file:/tmp/e3a.log \
    -semihosting -kernel "$OUT/semi_bad.bin" > /tmp/e3a.out 2> /tmp/e3a.err &
  pid=$!
  sleep 4
  kill $pid 2>/dev/null; wait $pid 2>/dev/null
  echo "--- stdout（前 2 行）---"; head -2 /tmp/e3a.out
  echo "--- stderr（前 2 行）---"; head -2 /tmp/e3a.err
  echo "--- 进程状态：见上面 kill 前的退出（Abort trap 表示 QEMU 自己 abort）---"
} > "$LOG/e3a-wrong-register-abort.txt" 2>&1

{
  echo "# ③-b 调用号放 a0（对）+ 专用 chardev"
  echo "\$ $QEMU ... -chardev file,id=vcSemi,path=/tmp/e3b.out -semihosting-config enable=on,target=native,chardev=vcSemi -kernel $OUT/semi.bin"
  rm -f /tmp/e3b.out /tmp/e3b-serial.log
  "$QEMU" -machine virt -m 512M -display none -bios default \
    -serial file:/tmp/e3b-serial.log -chardev file,id=vcSemi,path=/tmp/e3b.out \
    -semihosting-config enable=on,target=native,chardev=vcSemi \
    -kernel "$OUT/semi.bin" > /tmp/e3b.stdout 2> /tmp/e3b.stderr &
  pid=$!
  sleep 5
  kill $pid 2>/dev/null; wait $pid 2>/dev/null
  echo "--- chardev 文件（semihosting 输出）---"; xxd /tmp/e3b.out
  echo "--- stdout 里有没有 OpenSBI 与 SBI 输出 ---"; grep -a -c -E "OpenSBI|SEMI PROBE" /tmp/e3b.stdout
  echo "--- stderr 里有没有 ---"; grep -a -c -E "OpenSBI|SEMI PROBE" /tmp/e3b.stderr
  echo "--- -serial file: 的字节数 ---"; wc -c < /tmp/e3b-serial.log
} > "$LOG/e3b-semihosting-chardev.txt" 2>&1

{
  echo "# ③-c 只给 -semihosting（不给 chardev）"
  rm -f /tmp/e3c-serial.log
  "$QEMU" -machine virt -m 512M -display none -bios default \
    -serial file:/tmp/e3c-serial.log -semihosting -kernel "$OUT/semi.bin" \
    > /tmp/e3c.stdout 2> /tmp/e3c.stderr &
  pid=$!
  sleep 5
  kill $pid 2>/dev/null; wait $pid 2>/dev/null
  echo "--- stdout 中的关键行 ---"; grep -a -E "Platform Console Device|SEMI PROBE|^S[0-9]" /tmp/e3c.stdout
  echo "--- stderr 中的关键行 ---"; grep -a -E "^S[0-9]|SEMIHOSTING" /tmp/e3c.stderr
  echo "--- -serial file: 的字节数（0 表示串口文件什么都没收到）---"; wc -c < /tmp/e3c-serial.log
} > "$LOG/e3c-semihosting-no-chardev.txt" 2>&1

cat "$LOG/e3a-wrong-register-abort.txt"
echo '=========='
cat "$LOG/e3b-semihosting-chardev.txt"
echo '=========='
cat "$LOG/e3c-semihosting-no-chardev.txt"
