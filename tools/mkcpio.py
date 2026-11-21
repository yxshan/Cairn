#!/usr/bin/env python3
"""把一个目录打成 **CPIO newc** 归档（Linux initramfs 用的格式）。

为什么选它：
  · 所有字段都是 **8 位十六进制 ASCII** —— 不用处理字节序，眼验也容易
  · 格式只有两种记录（头 + 数据），头 110 字节
  · 它是**真实世界在用的**格式，不是为本项目发明的

用法：mkcpio.py <输出文件> <路径=源文件[@八进制权限]>...
"""

# 文件级说明（标签写在 # 注释里，与本仓库其余文件的约定一致）。
#
# @brief 把若干源文件打成 CPIO newc 归档（Linux initramfs 用的格式）。
# @resp   生成归档头与数据段、按 4 字节补齐、给每个条目定一个权限位，
#         并以 TRAILER 条目收尾。
# @nonresp 不决定归档里放哪些程序（那份清单在 Makefile 里），
#         不压缩、不做校验和。
# @onfail 参数不足时打印用法并返回 2；源文件打不开时由 Python 自身的异常终止，
#         不会产出半截归档（归档只在全部条目凑齐之后才写盘）。

import sys, os

HDR = 110          # 6(magic) + 13*8


# 归档条目的 mtime（cpio 头的第 6 个字段，newc 布局）。
# 写【固定值】而不是"现在"：① 可复现构建（同一份源码两次打包逐字节相同）；
# ② 内核侧的判据才能写"非零且像真实时间戳"。可用环境变量 ARCHIVE_MTIME 覆盖。
MTIME = int(os.environ.get("ARCHIVE_MTIME", "1600000000"))


def entry(name: str, data: bytes, mode: int, ino: int) -> bytes:
    namez = name.encode() + b"\0"
    fields = [ino, mode, 0, 0, 1, MTIME, len(data), 0, 0, 0, 0, len(namez), 0]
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
        # 可执行位改用显式驱动位：`path=src[@八进制权限]`。
        # 旧规则是 `src.endswith(".elf")`，于是 `user/busybox`（没有后缀、但确实是可执行文件）
        # 会以 0644 进归档 —— `ls -l` 的权限段与 `st_mode` 的合成都会被它带偏
        # （取得审计与 B3 的 P0-8 都点了这一条；权限位的语义参见 ADR-0014）。
        # 默认仍然是 `.elf` 给 0755、其余给 0644，所以既有条目一个都没变。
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
