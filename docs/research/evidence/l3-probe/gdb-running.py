#!/usr/bin/env python3
"""实验四②：在*一条* gdbstub 连接里依次做五件事，把"哪一步能读、读到什么"摆出来。

实测（QEMU 11.0.0）：运行态读被拒（E14，因为低地址在内核自己的页表里没映射），
^C 不回停止包，但随后的读可用 —— 且必须用内核 VA（ELF 里的符号地址），
不能用物理地址。
"""
import socket

def pkt(b):
    return b"$" + b + b"#" + f"{sum(b) & 0xff:02x}".encode()

def rd(s, t=3.0):
    s.settimeout(t)
    out = b""
    try:
        while True:
            c = s.recv(65536)
            if not c:
                break
            out += c
            if b"#" in out:
                break
    except socket.timeout:
        pass
    return out

s = socket.create_connection(("127.0.0.1", 12399), timeout=5)
print("connect + qSupported ->", rd(s))
print("运行中 m8034f028,8 ->", end=" ")
s.sendall(pkt(b"m8034f028,8"))
print(rd(s))
print("^C ->", end=" ")
s.sendall(b"\x03")
print(rd(s))
print("打断后 m8034f028,8（低地址 = 运行期未映射）->", end=" ")
s.sendall(pkt(b"m8034f028,8"))
print(rd(s))
print("打断后 mFFFFFFFE08034F028,8（g_trap_count 的内核 VA）->", end=" ")
s.sendall(pkt(b"mffffffe08034f028,8"))
print(rd(s))
print("打断后 mFFFFFFFE08034F078,8（g_cap，磁盘 1 MiB/512 = 0x800）->", end=" ")
s.sendall(pkt(b"mffffffe08034f078,8"))
print(rd(s))
s.close()
