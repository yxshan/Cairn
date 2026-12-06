#!/usr/bin/env python3
"""在 QEMU 串口上驱动真实的 BusyBox 交互终端并记录验收证据。"""

import argparse
import hashlib
import json
from pathlib import Path
import re
import shlex
import subprocess
import time

ROOT = Path(__file__).resolve().parents[2]
BUILD = Path("build/shell")
PROMPT = b"cairn$ "


class Session:
    def __init__(self, guest, log):
        self.guest = guest
        self.log = log
        self.offset = 0
        self.inputs = []

    def expect(self, marker):
        deadline = time.monotonic() + 12
        while time.monotonic() < deadline:
            data = self.log.read_bytes()
            if b"PANIC" in data or b"n33: FAIL" in data:
                break
            found = data.find(marker, self.offset)
            if found >= 0:
                before = data[self.offset:found]
                self.offset = found + len(marker)
                return before
            if self.guest.poll() is not None:
                break
            time.sleep(0.025)
        raise AssertionError(f"missing {marker!r} from byte {self.offset}")

    def send(self, data):
        self.inputs.append(data.hex())
        self.guest.stdin.write(data)
        self.guest.stdin.flush()


def check_shell(tty):
    tty.expect(PROMPT)
    tty.send(b"echo n32-SHELLX")
    tty.expect(b"echo n32-SHELLX")
    tty.send(b"\x7f\r")
    editing = tty.expect(b"\r\nn32-SHELL\r\n")
    assert b"\x08" in editing and b"echo n32-SHELLX" not in editing, editing
    tty.expect(PROMPT)

    tty.send(b"printf 'n32-ready\\n'; IFS= read -r value; printf 'n32-line <%s>\\n' \"$value\"\r")
    tty.expect(b"\r\nn32-ready\r\n")
    tty.send(b"DATAx")
    tty.expect(b"DATAx")
    tty.send(b"\x7f!\r")
    canonical = tty.expect(b"\r\nn32-line <DATA!>\r\n")
    assert canonical == b"\x08 \x08!", canonical
    tty.expect(PROMPT)

    tty.send(b"printf 'n32-wait-eof\\n'; IFS= read -r value || echo n32-read-eof\r")
    tty.expect(b"\r\nn32-wait-eof\r\n")
    tty.send(b"\x04")
    tty.expect(b"n32-read-eof\r\n")
    tty.expect(PROMPT)


def expect_two_interrupts(tty):
    processes = set()
    for _ in range(2):
        before = tty.expect(b" terminated by signal 2 (default action)\r\n")
        match = re.search(rb"\[m0\] sig: pid=(\d+)$", before)
        assert match is not None and match[1] != b"1", before
        processes.add(match[1])
    assert len(processes) == 2, processes
    tty.expect(PROMPT)


def check_foreground(tty):
    tty.send(b"/bin/n3-job rights\r")
    tty.expect(b"\r\nn33: rights OK\r\n")
    tty.expect(PROMPT)
    tty.send(b"/bin/n3-job background & /bin/busybox sleep 1\r")
    tty.expect(b"\r\nn33: background read refused\r\n")
    tty.expect(PROMPT)

    tty.send(b"/bin/busybox sleep 30 | /bin/busybox cat\r")
    for _ in range(2):
        tty.expect(b" -> /bin/busybox (entry=")
    time.sleep(0.2)  # 两段均进入自己的 sleep/read 后才发送键盘中断。
    tty.send(b"\x03")
    expect_two_interrupts(tty)
    tty.send(b"echo n33-first-resumed\r")
    tty.expect(b"\r\nn33-first-resumed\r\n")
    tty.expect(PROMPT)

    tty.send(b"/bin/busybox sleep 30 & bg=$!; /bin/n3-job spin | /bin/n3-job spin\r")
    before = tty.expect(b" -> /bin/busybox (entry=")
    background = re.search(rb"\[m0\] execve: pid=(\d+)$", before)
    assert background is not None, before
    for _ in range(2):
        tty.expect(b"\r\nn33: spin ready\r\n")
    # 先使一行可读，再测试 Ctrl-C 仍能进入不读 stdin 的前台程序。
    tty.send(b"\r\x03")
    expect_two_interrupts(tty)
    tty.send(b'kill "$bg"; /bin/busybox sleep 1; echo n33-background-ok\r')
    tty.expect(b"[m0] sig: pid=" + background[1] + b" terminated by signal 15 (default action)")
    tty.expect(b"\r\nn33-background-ok\r\n")
    tty.expect(PROMPT)


def check_restricted(tty):
    tty.send(b"/bin/cairn-run /bin/busybox cat < /hello.txt > /n6-stdout && echo n6-launch-ok\r")
    tty.expect(b"\r\nn6-launch-ok\r\n")
    tty.expect(PROMPT)
    tty.send(b"/bin/busybox cat /n6-stdout\r")
    tty.expect(b"\r\nhello from the initramfs\r\n")
    tty.expect(PROMPT)
    tty.send(b"/bin/cairn-run /bin/busybox cat /hello.txt < /hello.txt > /n6-denied || echo n6-denied-ok\r")
    tty.expect(b"\r\nn6-denied-ok\r\n")
    tty.expect(PROMPT)
    tty.send(b"test ! -s /n6-denied && echo n6-unchanged-ok\r")
    tty.expect(b"\r\nn6-unchanged-ok\r\n")
    tty.expect(PROMPT)


def check_quiet_output(tty):
    tty.send(b"printf '[m0] application output\\n'; printf 'app stderr\\n' >&2; "
             b"/bin/busybox cat /missing-quiet-output\r")
    tty.expect(b"\r\n[m0] application output\r\n")
    tty.expect(b"app stderr\r\n")
    tty.expect(b"cat: can't open '/missing-quiet-output': No such file or directory\r\n")
    tty.expect(PROMPT)

    tty.send(b"/bin/n3-job spin | /bin/n3-job spin\r")
    for _ in range(2):
        tty.expect(b"n33: spin ready\r\n")
    tty.send(b"\x03")
    tty.expect(PROMPT)
    tty.send(b"echo shell-resumed\r")
    tty.expect(b"\r\nshell-resumed\r\n")
    tty.expect(PROMPT)


def shutdown(tty):
    tty.send(b"\x04")
    tty.expect(b"[cairn] shell exited (0)")
    assert tty.guest.wait(timeout=5) == 0


def source_hashes():
    paths = [ROOT / name for name in ("Makefile", "linker.ld", "user/busybox", "user/hello.txt")]
    for directory in ("src", "include", "user", "test", "verify", "tools"):
        paths.extend(path for path in (ROOT / directory).rglob("*")
                     if path.suffix in {".cpp", ".hpp", ".h", ".S", ".py", ".sh", ".ld"})
    return {str(path.relative_to(ROOT)): hashlib.sha256(path.read_bytes()).hexdigest()
            for path in sorted(paths)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("label")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--foreground", action="store_true", help="启用内核日志，验证前台进程组")
    mode.add_argument("--quiet-output", action="store_true", help="验证默认终端输出与 Ctrl-C")
    parser.add_argument("--restricted", action="store_true", help="同时验证受限启动")
    args = parser.parse_args()
    if not re.fullmatch(r"[a-zA-Z0-9_-]+", args.label):
        parser.error("label must contain only letters, digits, _ or -")
    name = "n33-raw" if args.foreground else "n32-raw"
    if args.restricted:
        name = "n6-raw"
    raw = ROOT / "docs/v15" / name / args.label
    if args.quiet_output:
        raw = ROOT / "docs/v16/raw" / args.label
    raw.mkdir(parents=True, exist_ok=False)

    make = ["make", "--no-print-directory", f"BUILD={BUILD}", "FAST=1", "N3_SERIAL=2"]
    if args.foreground:
        make.append("KERNEL_LOG=1")
    build = make + ["all", str(BUILD / "disk.img")]
    with (raw / "build.log").open("w") as output:
        subprocess.run(build, cwd=ROOT, stdout=output, stderr=subprocess.STDOUT, check=True)
    preview = subprocess.check_output(make + ["-n", "shell-run"], cwd=ROOT, text=True)
    command = shlex.split(next(line for line in preview.splitlines() if line.startswith("exec qemu-")))[1:]
    index = command.index("-nographic")
    command[index:index + 1] = ["-display", "none", "-monitor", "none", "-serial", "stdio"]
    disk = raw / "disk.img"
    disk.write_bytes(bytes(1024 * 1024))
    command = [word.replace(f"file={BUILD}/disk.img", f"file={disk}")
               .replace(f"path={BUILD}/trace.out", f"path={raw / 'trace.out'}") for word in command]
    manifest = {"build": build, "qemu": command, "source_sha256": source_hashes(),
                "image_sha256": {name: hashlib.sha256((ROOT / BUILD / name).read_bytes()).hexdigest()
                                 for name in ("kernel.bin", "initramfs.cpio")}}
    log = raw / "uart.log"
    result = 1
    with log.open("wb") as output, subprocess.Popen(
            command, cwd=ROOT, stdin=subprocess.PIPE, stdout=output, stderr=subprocess.STDOUT) as guest:
        tty = Session(guest, log)
        try:
            check_shell(tty)
            if args.foreground:
                check_foreground(tty)
                print("N3.3: foreground authority, both pipelines, background isolation and shell recovery OK")
            if args.restricted:
                check_restricted(tty)
                print("N6: BusyBox copies via granted stdio and cannot open the same file by path")
            if args.quiet_output:
                check_quiet_output(tty)
            shutdown(tty)
            if args.quiet_output:
                console = log.read_bytes().replace(b"[m0] application output", b"")
                diagnostics = [line for line in console.splitlines() if b"[m0]" in line]
                assert not diagnostics, f"unexpected kernel diagnostics: {diagnostics[:3]!r}"
                print("Terminal: application stdout, stderr, failed command and Ctrl-C visible without kernel logs")
            print("N3.2: prompt, command, shell edit, canonical read, both EOF paths OK")
            result = 0
        except (AssertionError, BrokenPipeError, subprocess.TimeoutExpired) as error:
            print(f"N3.2: {error}")
        finally:
            if guest.poll() is None:
                guest.kill()
                guest.wait(timeout=5)
    manifest.update(exit_code=result, uart_bytes_hex=tty.inputs, qemu_exit_code=guest.returncode)
    (raw / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    return result


if __name__ == "__main__":
    raise SystemExit(main())
