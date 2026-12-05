#!/usr/bin/env python3
"""v15 的聚焦反馈入口，使用真实构建和 syscall 程序。

@resp 构建镜像，从 Makefile 取得 QEMU 参数，以私有测试盘运行并检查所选阶段结果。
@nonresp 不替代完整 make test，不改写默认测试盘或历史证据。
@onfail 构建失败、超时、内核异常或任一所选阶段判据失败均退出非零。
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


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("label")
    parser.add_argument("--fast", action="store_true")
    parser.add_argument("--stage", choices=["n1", "n2", "n4", "n6"], default="n1")
    parser.add_argument("--timeout", type=float, default=180)
    args = parser.parse_args()
    stage = args.stage
    finished = "n6: resource accounting OK" if stage == "n6" else f"{stage}: child status="
    if args.timeout <= 0:
        parser.error("timeout must be positive")
    if not re.fullmatch(r"[a-zA-Z0-9_-]+", args.label):
        parser.error("label must contain only letters, digits, _ or -")
    raw = ROOT / f"docs/v15/{stage}-raw" / args.label
    raw.mkdir(parents=True, exist_ok=True)
    make = ["make", "--no-print-directory", f"FAST={int(args.fast)}"]
    with (raw / "build.log").open("w") as out:
        result = subprocess.run(make + ["all"], cwd=ROOT, stdout=out, stderr=subprocess.STDOUT)
    if result.returncode:
        print((raw / "build.log").read_text())
        return result.returncode
    for name in ["kernel.bin", "kernel.elf", "initramfs.cpio"]:
        if not (ROOT / "build" / name).is_file():
            raise RuntimeError(f"missing build/{name}")
    preview = subprocess.check_output(make + ["-n", "run"], cwd=ROOT, text=True)
    preview = preview.replace("\\\n", " ")
    line = next(line for line in preview.splitlines() if line.startswith("qemu-system-"))
    command = shlex.split(line.split(" > ", 1)[0])
    disk = raw / "disk.img"
    disk.write_bytes(bytes(1024 * 1024))
    command = [arg.replace("file=build/disk.img", f"file={disk}") for arg in command]
    fingerprint = {name: hashlib.sha256((ROOT / name).read_bytes()).hexdigest()
                   for name in ["build/kernel.bin", "build/initramfs.cpio", "user/busybox"]}
    sources = [ROOT / "Makefile", ROOT / "linker.ld"]
    for directory in ["src", "include", "user", "test", "verify", "tools"]:
        sources += [p for p in (ROOT / directory).rglob("*")
                    if p.is_file() and p.suffix in {".cpp", ".hpp", ".h", ".S", ".py", ".sh", ".ld"}]
    source_hashes = {str(p.relative_to(ROOT)): hashlib.sha256(p.read_bytes()).hexdigest()
                     for p in sorted(sources)}
    revision = subprocess.run(["git", "rev-parse", "HEAD"], cwd=ROOT, text=True,
                              capture_output=True)
    manifest = {"build": make + ["all"], "qemu": command, "sha256": fingerprint,
                "source_sha256": source_hashes, "commit": revision.stdout.strip() or "isolated-copy"}

    (raw / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    logfile = raw / "qemu.log"
    with logfile.open("w") as out:
        process = subprocess.Popen(command, cwd=ROOT, stdout=out, stderr=subprocess.STDOUT)
        try:
            deadline = time.monotonic() + args.timeout
            while time.monotonic() < deadline:
                log = logfile.read_text(errors="replace")
                if finished in log or "PANIC" in log or process.poll() is not None:
                    break
                time.sleep(0.1)
        finally:
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()
    log = logfile.read_text(errors="replace")
    for line in log.splitlines():
        if f"{stage}:" in line or "N2 waits:" in line or "lifecycle FAIL" in line or "PANIC" in line:
            print(line)
    ok = finished in log and bool(re.search(rf"{stage}: DONE checks=[1-9][0-9]* fails=0\r?$", log, re.M))
    ok = ok and bool(re.search(rf"^{stage}: child status=0\r?$", log, re.M)) and "PANIC" not in log
    if stage == "n2":
        ok = ok and bool(re.search(r"N2 waits: .*active=0 timer-switches=[1-4]\r?$", log, re.M))
    print(f"{'PASS' if ok else 'FAIL'}: {raw.relative_to(ROOT)}")
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
