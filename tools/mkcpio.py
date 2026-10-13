#!/usr/bin/env python3
"""把一个目录打成 **CPIO newc** 归档（Linux initramfs 用的格式）。

为什么选它：
  · 所有字段都是 **8 位十六进制 ASCII** —— 不用处理字节序，眼验也容易
  · 格式只有两种记录（头 + 数据），头 110 字节
  · 它是**真实世界在用的**格式，不是为本项目发明的

用法：mkcpio.py <输出文件> <路径=源文件>...
"""
import sys, os

HDR = 110          # 6(magic) + 13*8


def entry(name: str, data: bytes, mode: int, ino: int) -> bytes:
    namez = name.encode() + b"\0"
    fields = [ino, mode, 0, 0, 1, 0, len(data), 0, 0, 0, 0, len(namez), 0]
    out = b"070701" + b"".join(b"%08X" % f for f in fields)
    assert len(out) == HDR, len(out)
    out += namez
    out += b"\0" * ((-(HDR + len(namez))) % 4)      # 头 + 名字补齐到 4
    out += data
    out += b"\0" * ((-len(data)) % 4)               # 数据补齐到 4
    return out


def main() -> int:
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    out_path = sys.argv[1]
    blobs = []
    ino = 1
    for spec in sys.argv[2:]:
        path, src = spec.split("=", 1)
        with open(src, "rb") as f:
            data = f.read()
        # 可执行文件给 0755，其余 0644
        mode = 0o100755 if src.endswith(".elf") else 0o100644
        blobs.append(entry(path, data, mode, ino))
        ino += 1
    blobs.append(entry("TRAILER!!!", b"", 0, 0))
    with open(out_path, "wb") as f:
        f.write(b"".join(blobs))
    total = sum(len(b) for b in blobs)
    print(f"  ✓ initramfs：{out_path}（{total} 字节，{ino - 1} 个条目）")
    return 0


if __name__ == "__main__":
    sys.exit(main())
