#!/usr/bin/env python3
"""最小的 gdb remote serial protocol 客户端 + QEMU monitor 客户端。

存在理由：本机没有 riscv64-elf-gdb（`which gdb-multiarch riscv64-elf-gdb` 皆无），
而"崩溃后宿主读内核静态缓冲"这条路径非实测不可。gdbstub 的线上协议只有
`m<addr>,<len>` 这一条命令是这次要证的，所以直接说协议，不假装跑了 gdb。

用法：
  gdbrsp.py rsp   <host> <port> <hexaddr> <len>   读内存并打印 hex + ascii
  gdbrsp.py run   <host> <port> <hexaddr> <len>   先 continue，2 秒后 ^C 再读
  gdbrsp.py mon   <sockpath> <cmd>               发一条 monitor 命令，打印回复
"""

import re
import socket
import sys
import time


class Rsp:
    def __init__(self, host, port):
        self.s = socket.create_connection((host, int(port)), timeout=10)
        self.buf = b""

    def _recv_until_ack(self):
        """读到 '+'（或包内容）为止。"""
        return self.s.recv(4096)

    def cmd(self, payload):
        """发一个包，返回响应正文（校验和必须算对：算错 QEMU 静默丢包）。"""
        body = payload.encode()
        csum = sum(body) & 0xFF
        self.s.sendall(b"$" + body + b"#" + f"{csum:02x}".encode())
        data = b""
        deadline = time.time() + 10
        while time.time() < deadline:
            chunk = self.s.recv(8192)
            if not chunk:
                break
            data += chunk
            # 响应包以 $ 开头、#xx 结尾
            if b"$" in data and b"#" in data.split(b"$")[-1]:
                break
        text = data.decode("latin-1")
        # 剥掉 ack/包壳
        if "$" in text:
            body = text.split("$", 1)[1]
            body = body.split("#", 1)[0]
            return body
        return text

    def interrupt(self):
        """发 ^C。实测：QEMU 有时不回 T05 停止包（或不回任何字节），
        所以这里必须容忍超时，并把"没回"如实记下来。"""
        self.s.sendall(b"\x03")
        self.s.settimeout(3)
        try:
            return self.s.recv(4096)
        except socket.timeout:
            return b"(no stop-reply within 3s)"


def show_mem(hexdata):
    raw = bytes.fromhex(hexdata) if hexdata and len(hexdata) % 2 == 0 else b""
    print(f"  hex   : {hexdata[:128]}{'...' if len(hexdata) > 128 else ''}")
    printable = "".join(chr(b) if 32 <= b < 127 else "." for b in raw[:64])
    print(f"  ascii : {printable}")
    return raw


def main():
    mode = sys.argv[1]
    if mode == "qmp":
        # 用 QMP 的 human-monitor-command 跑 HMP 命令：回包是干净的 JSON 字符串，
        # 不像 `-monitor unix:` 那样逐字符回显 + 夹 ANSI 转义。
        import json

        path, cmd = sys.argv[2], sys.argv[3]
        s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        s.connect(path)
        s.settimeout(5)
        greeting = s.recv(65536).decode("latin-1")
        print("  QMP greeting:", json.loads(greeting.splitlines()[-1])["QMP"]["version"]["qemu"])
        for req in (
            {"execute": "qmp_capabilities"},
            {"execute": "human-monitor-command", "arguments": {"command-line": cmd}},
        ):
            s.sendall((json.dumps(req) + "\n").encode())
            print("  reply:", s.recv(65536).decode("latin-1").strip()[:600])
        return

    if mode == "mon":
        path, cmd = sys.argv[2], sys.argv[3]
        s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        s.connect(path)
        s.settimeout(3)
        time.sleep(0.3)
        try:
            s.recv(65536)
        except socket.timeout:
            pass
        s.sendall((cmd + "\n").encode())
        time.sleep(0.8)
        out = b""
        try:
            while True:
                chunk = s.recv(65536)
                if not chunk:
                    break
                out += chunk
        except socket.timeout:
            pass
        txt = out.decode("latin-1")
        # monitor 会逐字符回显并夹带 ANSI 序列；剥掉它们再打印
        txt = re.sub(r"\x1b\[[0-9;]*[A-Za-z]", "", txt)
        txt = re.sub(r"\x1b\[[0-9;]*[A-Za-z]", "", txt)
        txt = txt.replace("\r", "")
        lines = [ln for ln in txt.split("\n") if ln.strip()]
        print("\n".join(lines[-15:])[:2000])
        return

    host, port, addr, length = sys.argv[2], sys.argv[3], sys.argv[4], sys.argv[5]
    r = Rsp(host, port)
    print("  qSupported:", r.cmd("qSupported:multiprocess+")[:120])
    if mode == "run":
        print("  continue:", r.cmd("c"))
        time.sleep(2.0)
        print("  ^C      :", r.interrupt()[:80])
    if mode == "int":
        # 先打断（）让 vCPU 停下，再读：运行态直接读会得到 E14（见报告）。
        print("  ^C      :", r.interrupt()[:80])
        time.sleep(0.3)
    resp = r.cmd(f"m{addr},{length}")
    print(f"  m{addr},{length} -> {len(resp)} hex chars")
    show_mem(resp)


if __name__ == "__main__":
    main()
