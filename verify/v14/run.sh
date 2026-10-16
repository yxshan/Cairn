#!/bin/bash
# ★ verifier t8：把一份**独立探针**当成 `/init` 跑起来 —— 不碰任何实现源码，也不碰 build/ 里的任何产物。
#
# 关键点（为什么这么做，而不是"改 Makefile 加个程序"）：
#   · 内核与全部对象文件都由被测的 Makefile **原样构建**：`make` 先把一切建好；
#     随后我只从 `make -Bn all` 的**链接命令行**里取对象清单（Makefile 是唯一权威来源），
#     把 `build/fs/initramfs.S.o` 换成"指向我的变体 initramfs"的那一个，重新链接。
#   · 变体 initramfs 与变体 .S 都落在 `build/v14v/`，**绝不覆盖** `build/initramfs.cpio`
#     （覆盖它会被 Makefile 的 cpio 规则重新生成，`/init` 的替换会静默丢失 —— 一个很容易踩的坑）。
#   · 因此跑完不需要"还原"，build/ 自始至终就是 `make test` 用的那一份；
#     被测二进制在运行前后各取一次 sha256，写进日志。
#
# 用法：run.sh <探针名> <日志名>
#   run.sh v14_capacity capacity   # clone 容量/泄漏探针
#   run.sh v14_verify   verify     # 逐系统调用语义探针
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
cd "$ROOT"

PROBE="${1:?用法: run.sh <探针名> <日志名>}"
LOGNAME="${2:?用法: run.sh <探针名> <日志名>}"
RAW="${V14V_RAW:-docs/v1/t8-raw}"
WORK="build/v14v"
mkdir -p "$RAW" "$WORK"

LLVM=/opt/homebrew/opt/llvm/bin
ARCHFLAGS="--target=riscv64-unknown-elf -march=rv64gc -mabi=lp64 -mcmodel=medany -mno-relax"
USERFLAGS="$ARCHFLAGS -std=c++20 -ffreestanding -fno-exceptions -fno-rtti -fno-threadsafe-statics \
  -nostdlib -nostdinc++ -Wall -Wextra -Werror -O2 -ffunction-sections -fdata-sections \
  -DDSH_MEMTEST_FAST=0 -Iuser"

echo "== 探针 $PROBE =="

# ---- 0. 被测构建必须已经存在（缺了就补一次 make）；记录指纹 ----
if [ ! -f build/kernel.bin ] || [ ! -f build/kernel.elf ] || [ ! -f build/initramfs.cpio ]; then
  echo "  · build/ 不完整，先 make"
  make > /dev/null
fi
for f in build/kernel.bin build/kernel.elf build/initramfs.cpio user/busybox; do
  test -f "$f" || { echo "✗ 缺少 $f" >&2; exit 1; }
done
{
  echo "# 探针运行**之前**的被测构建指纹"
  shasum -a 256 build/kernel.bin build/kernel.elf build/initramfs.cpio user/busybox
} > "$RAW/hashes_${LOGNAME}.txt"

# ---- 1. 编译探针（与内核用户程序**完全相同的旗标**）----
"$LLVM/clang++" $USERFLAGS -c "verify/v14/${PROBE}.cpp" -o "$WORK/${PROBE}.o"
riscv64-elf-ld -T user/user.ld -nostdlib --no-relax \
  -o "$WORK/user_${PROBE}.elf" "$WORK/${PROBE}.o" build/user_rt.o

# ---- 2. 变体 initramfs：**只有 `/init` 这一个条目**被换成探针 ----
# ★ t14：条目清单不再硬编码，而是从 Makefile 自己的 mkcpio 命令行取（`make -Bn`），
#   于是 Makefile 以后再加 `/bin/xxx` 时这里不会静默漏掉（t10/t13 就各加过一个）。
MAKE_N="$(make -Bn all)"
CPIOLINE="$(printf '%s\n' "$MAKE_N" | grep -m1 'tools/mkcpio.py')"
test -n "$CPIOLINE" || { echo "✗ 没能从 make -Bn 里取到 mkcpio 命令行" >&2; exit 1; }
printf '%s\n' "$CPIOLINE" > "$RAW/cpioline_${LOGNAME}.txt"
VCPIO="$(printf '%s\n' "$CPIOLINE" \
  | sed -e "s|build/initramfs.cpio|$WORK/initramfs.cpio|" \
        -e "s|/init=build/user_init.elf|/init=$WORK/user_${PROBE}.elf|")"
grep -q "/init=$WORK/user_${PROBE}.elf" <<<"$VCPIO" || { echo "✗ /init 替换失败" >&2; exit 1; }
eval "$VCPIO"

# ---- 3. 变体 initramfs.S（只改 .incbin 的路径）----
sed "s|build/initramfs.cpio|$WORK/initramfs.cpio|" src/fs/initramfs.S > "$WORK/initramfs.S"
grep -q "$WORK/initramfs.cpio" "$WORK/initramfs.S" || { echo "✗ incbin 路径替换失败" >&2; exit 1; }
"$LLVM/clang++" $ARCHFLAGS -Iinclude -DDSH_RAM_MB=512 -c "$WORK/initramfs.S" -o "$WORK/initramfs.S.o"

# ---- 4. 从 Makefile 的链接命令行取对象清单，替换掉 initramfs.S.o 后重新链接 ----
LINKLINE="$(printf '%s\n' "$MAKE_N" | grep -m1 'riscv64-elf-ld -T linker.ld')"
test -n "$LINKLINE" || { echo "✗ 没能从 make -Bn 里取到链接命令行" >&2; exit 1; }
printf '%s\n' "$LINKLINE" > "$RAW/linkline_${LOGNAME}.txt"
VLINK="$(printf '%s\n' "$LINKLINE" \
  | sed -e "s|build/fs/initramfs.S.o|$WORK/initramfs.S.o|" \
        -e "s|-o build/kernel.elf|-o $WORK/kernel.elf|" \
        -e "s|-Map build/kernel.map|-Map $WORK/kernel.map|")"
printf '%s\n' "$VLINK" >> "$RAW/linkline_${LOGNAME}.txt"
eval "$VLINK"
riscv64-elf-objcopy -O binary "$WORK/kernel.elf" "$WORK/kernel_variant.bin"
echo "  ✓ 变体内核：$WORK/kernel_variant.bin（$(wc -c < "$WORK/kernel_variant.bin" | tr -d ' ') 字节）"
{
  echo "# 变体内核（只有嵌入的 initramfs 与 /init 不同）"
  shasum -a 256 "$WORK/kernel_variant.bin"
} >> "$RAW/hashes_${LOGNAME}.txt"

# ---- 5. 跑 QEMU：轮询完成标记，不用固定等待 ----
# 每份日志一个独立的盘镜像：两个 run.sh 并行时不会互相抢 QEMU 的写锁
DISKIMG="$WORK/disk_${LOGNAME}.img"
dd if=/dev/zero of="$DISKIMG" bs=512 count=2048 2>/dev/null
LOG="$RAW/${LOGNAME}.log"
: > "$LOG"
qemu-system-riscv64 -machine virt -m 512M -nographic -bios default \
  -kernel "$WORK/kernel_variant.bin" \
  -drive if=none,file="$DISKIMG",format=raw,id=hd0 \
  -device virtio-blk-device,drive=hd0 -global virtio-mmio.force-legacy=false \
  > "$LOG" 2>&1 &
QPID=$!
for _ in $(seq 1 150); do
  grep -q 'DONE' "$LOG" 2>/dev/null && break
  sleep 2
done
kill $QPID 2>/dev/null || true
wait $QPID 2>/dev/null || true
echo "  ✓ QEMU 日志：$LOG（$(wc -l < "$LOG" | tr -d ' ') 行）"
grep -c 'DONE' "$LOG" >/dev/null 2>&1 || true
tail -3 "$LOG"
