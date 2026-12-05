#!/usr/bin/env python3
"""N3 串口探针：给独立 QEMU 的 UART 注入字节并保存原始结果。

@resp 验证空读、ppoll 唤醒、实际字节及权限，记录构建参数与镜像摘要。
@nonresp 不修改默认测试盘，不用宿主终端信号代替访客字节。
@onfail 构建失败、错误输出、超时或验收标记缺失返回非零。
"""
import argparse
import hashlib
import json
from pathlib import Path
import re
import shlex
import subprocess
import time

ROOT = Path(__file__).resolve().parents[2]


def wait_for(process, log, marker, delay=0):
    deadline = time.monotonic() + 35
    while time.monotonic() < deadline:
        data = log.read_bytes()
        if b"n3: FAIL" in data or b"PANIC" in data or process.poll() is not None:
            return False
        if marker in data:
            time.sleep(delay)
            data = log.read_bytes()
            return b"n3: FAIL" not in data and b"PANIC" not in data and process.poll() is None
        time.sleep(0.025)
    return False


def run_guest(command, log):
    with log.open("wb") as out:
        with subprocess.Popen(command, cwd=ROOT, stdin=subprocess.PIPE, stdout=out,
                              stderr=subprocess.STDOUT) as process:
            try:
                for marker, value in [(b"n3: READ", b"R"), (b"n3: POLL", b"x\0Z")]:
                    if not wait_for(process, log, marker, delay=0.2):
                        return False
                    process.stdin.write(value)
                    process.stdin.flush()
                return wait_for(process, log, b"[n3] serial probe OK")
            finally:
                if process.poll() is None:
                    process.terminate()
                    try:
                        process.wait(timeout=5)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.wait()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("label")
    args = parser.parse_args()
    if not re.fullmatch(r"[a-zA-Z0-9_-]+", args.label):
        parser.error("label must contain only letters, digits, _ or -")
    raw = ROOT / "docs/v15/n3-raw" / args.label
    raw.mkdir(parents=True, exist_ok=False)
    make = ["make", "--no-print-directory", "FAST=1", "N3_SERIAL=1"]
    with (raw / "build.log").open("w") as out:
        built = subprocess.run(make + ["all"], cwd=ROOT, stdout=out, stderr=subprocess.STDOUT)
    if built.returncode:
        print((raw / "build.log").read_text()[-4000:])
        return built.returncode
    preview = subprocess.check_output(make + ["-n", "run"], cwd=ROOT, text=True).replace("\\\n", " ")
    line = next(s for s in preview.splitlines() if s.startswith("qemu-system-"))
    command = shlex.split(line.split(" > ", 1)[0])
    i = command.index("-nographic")
    command[i:i + 1] = ["-display", "none", "-monitor", "none", "-serial", "stdio"]
    disk = raw / "disk.img"
    disk.write_bytes(bytes(1024 * 1024))
    command = [x.replace("file=build/disk.img", f"file={disk}")
               .replace("path=build/trace.out", f"path={raw / 'trace.out'}") for x in command]
    sources = [ROOT / "Makefile", ROOT / "linker.ld"]
    for directory in ["src", "include", "user", "test", "verify", "tools"]:
        sources += [file for file in (ROOT / directory).rglob("*")
                    if file.is_file() and file.suffix in {".cpp", ".hpp", ".h", ".S", ".py", ".sh", ".ld"}]
    manifest = {
        "build": make + ["all"],
        "qemu": command,
        "sha256": {name: hashlib.sha256((ROOT / name).read_bytes()).hexdigest()
                   for name in ["build/kernel.bin", "build/initramfs.cpio"]},
        "source_sha256": {str(file.relative_to(ROOT)): hashlib.sha256(file.read_bytes()).hexdigest()
                          for file in sorted(sources)},
        "uart_bytes_hex": ["52", "78005a"],
        "host_delay_seconds": 0.2,
    }
    log = raw / "qemu.log"
    ok = run_guest(command, log)
    output = log.read_text(errors="replace")
    ok = ok and "n3: DONE" in output and "[n3] grant lifecycle OK" in output
    manifest["exit_code"] = int(not ok)
    (raw / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    for entry in output.splitlines():
        if "n3:" in entry or "[n3]" in entry or "PANIC" in entry:
            print(entry)
    return int(not ok)


if __name__ == "__main__":
    raise SystemExit(main())
