#!/usr/bin/env python3
"""把一个目录打成 **CPIO newc** 归档（Linux initramfs 用的格式）。

为什么选它：
  · 所有字段都是 **8 位十六进制 ASCII** —— 不用处理字节序，眼验也容易
  · 格式只有两种记录（头 + 数据），头 110 字节
  · 它是**真实世界在用的**格式，不是为本项目发明的

用法：mkcpio.py <输出文件> <路径=源文件[@八进制权限]>...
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
        # ★ 可执行位按**显式驱动位**：`path=src[@八进制权限]`。
        #   旧规则是 `src.endswith(".elf")`，于是 `user/busybox`（无后缀、但确实是可执行文件）
        #   会进归档成 0644 —— `ls -l` 的权限段与 ADR-0014 的 `st_mode` 合成会被它带偏
        #   （t2 的取得审计与 B3 §P0-8 都点了这一条）。
        #   默认仍然是 `.elf` ⇒ 0755、其余 ⇒ 0644，所以既有条目一个都没变。
        mode_oct = None
        if "@" in src:
            src, mode_oct = src.rsplit("@", 1)
        with open(src, "rb") as f:
            data = f.read()
        if mode_oct is not None:
            perm = int(mode_oct, 8)
        else:
            perm = 0o755 if src.endswith(".elf") else 0o644
        mode = 0o100000 | perm                     # S_IFREG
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
