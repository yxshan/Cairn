#!/usr/bin/env python3
"""Run Cairn persistence and restricted-launch probes on disposable QEMU disks."""

import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess
import tempfile
import zlib
import struct

from interactive import ROOT, PROMPT, Session, shutdown, source_hashes

# The verifier shares the host formatter and QEMU configuration with the user entry.
import importlib.util

spec = importlib.util.spec_from_file_location("cairn_data_tool", ROOT / "tools/data_volume.py")
volume = importlib.util.module_from_spec(spec)
spec.loader.exec_module(volume)


def n52_probe(tty, probe):
    tty.send(f"/bin/n52 {probe}\r".encode())
    observed = tty.expect(b"\r\nn52: OK\r\n")
    assert b"n52: FAIL" not in observed
    tty.expect(PROMPT)


def boot(raw, image, name, probe, marker, configuration=None, *, build=volume.BUILD):
    command = volume.qemu_arguments(image, build)
    index = command.index("-nographic")
    command[index:index+1] = ["-display", "none", "-monitor", "none", "-serial", "stdio"]
    drive = command.index("-drive") + 1
    if configuration == "no-flush":
        command[drive] = command[drive].replace("cache=writeback", "cache=writethrough")
        index = command.index("-device") + 1
        command[index] += ",config-wce=off,write-cache=off,x-enable-wce-if-config-wce=off"
    elif configuration is not None:
        command[drive] = command[drive].replace("file=", f"file=blkdebug:{configuration}:", 1) + ",werror=report"
    log = raw / f"{name}.log"
    before = digest(image)
    with log.open("wb") as output, subprocess.Popen(
        command, cwd=ROOT, stdin=subprocess.PIPE, stdout=output, stderr=subprocess.STDOUT
    ) as guest:
        tty = Session(guest, log)
        try:
            tty.expect(marker)
            tty.expect(PROMPT)
            if isinstance(probe, str):
                n52_probe(tty, probe)
            else:
                probe(tty)
            shutdown(tty)
        finally:
            if guest.poll() is None:
                guest.kill()
                guest.wait(timeout=5)
    result = {"qemu": command, "probe": probe if isinstance(probe, str) else probe.__name__,
              "image_before": before, "image_after": digest(image),
              "uart_bytes_hex": tty.inputs, "qemu_exit_code": guest.returncode}
    print(f"PASS: {name}")
    return result


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def malformed():
    valid = volume.empty_image()
    version = bytearray(valid)
    struct.pack_into("<I", version, 8, 2)
    crc = bytearray(valid)
    crc[40] ^= 1
    bounds = bytearray(valid)
    # Corrupt a directory record while recomputing the CRC to test the decoder.
    struct.pack_into("<I", bounds, 512 + 16, 0xFFFFFFFF)
    struct.pack_into("<I", bounds, 40, 0)
    struct.pack_into("<I", bounds, 40, zlib.crc32(bounds[:512 + 8192]))
    legacy = bytearray(1024 * 1024)
    magic = 0x4f535631
    struct.pack_into("<IIQQ", legacy, 0, magic, 1, 1, magic ^ (1 << 32) ^ 0x9e3779b97f4a7c15)
    return {"zero": bytes(len(valid)), "legacy": legacy, "version": version, "crc": crc, "bounds": bounds}


def exercise(raw, workspace):
    image = workspace / "data.img"
    volume.create(image)
    initial = digest(image)
    try:
        volume.create(image)
    except FileExistsError:
        assert digest(image) == initial
    else:
        raise AssertionError("formatter accepted an existing path")
    mounted = b"[data] mounted /data"
    results = {"write": boot(raw, image, "write", "prepare", mounted),
               "restart": boot(raw, image, "restart", "read", mounted)}
    assert results["write"]["image_after"] == results["restart"]["image_before"]
    assert results["restart"]["image_after"] == results["restart"]["image_before"]

    for name, contents in malformed().items():
        disk = workspace / f"{name}.img"
        disk.write_bytes(contents)
        result = boot(raw, disk, name, "reject", b"[data] mount rejected:")
        assert result["image_after"] == result["image_before"], name
        results[name] = result

    disk = workspace / "no-flush.img"
    volume.create(disk)
    result = boot(raw, disk, "no-flush", "reject", b"mount rejected: flush unsupported", "no-flush")
    assert result["image_before"] == result["image_after"]
    results["no-flush"] = result

    broken = raw / "blkdebug.conf"
    broken.write_text("""[set-state]
event = "write_aio"
state = "1"
new_state = "2"

[inject-error]
event = "flush_to_disk"
state = "2"
errno = "5"
immediately = "on"
once = "on"
""")
    disk = workspace / "error.img"
    volume.create(disk)
    results["io-error"] = boot(raw, disk, "io-error", "io-error", mounted, broken)
    return results


def exercise_tree(raw, workspace):
    image = workspace / "tree.img"
    volume.create(image)
    mounted = b"[data] mounted /data"
    results = {}
    for name in ("tree-write", "tree-finish", "tree-read"):
        results[name] = boot(raw, image, name, name, mounted)
    assert results["tree-write"]["image_after"] == results["tree-finish"]["image_before"]
    assert results["tree-finish"]["image_after"] == results["tree-read"]["image_before"]
    assert results["tree-read"]["image_after"] == results["tree-read"]["image_before"]
    space = workspace / "space.img"
    volume.create(space)
    results["tree-space"] = boot(raw, space, "tree-space", "tree-space", mounted)
    return results


def confirm(tty, command, marker):
    tty.send(command + b"; if [ $? -eq 0 ]; then echo " + marker + b"; fi\r")
    tty.expect(b"\r\n" + marker + b"\r\n")
    tty.expect(PROMPT)


def restricted_write(tty):
    confirm(tty, b"/bin/busybox mkdir /data/n6", b"n62-directory")
    confirm(tty, b"/bin/cairn-run /bin/busybox cat < /hello.txt > /data/n6/saved", b"n62-copy")
    tty.send(b"/bin/cairn-run /bin/busybox cat /hello.txt < /hello.txt > /n62-denied\r")
    tty.expect(b"cat: can't open '/hello.txt': Permission denied")
    tty.expect(PROMPT)
    confirm(tty, b'test "$?" -eq 1 && test ! -s /n62-denied', b"n62-denied")
    confirm(tty, b"/bin/cairn-sync /data/n6/saved && /bin/cairn-sync -d /data/n6 "
            b"&& /bin/cairn-sync -d /data", b"n62-synced")
    confirm(tty, b"printf volatile > /data/n6/unsynced && test -s /data/n6/unsynced", b"n62-volatile")


def restricted_read(tty):
    tty.send(b"/bin/busybox cat /data/n6/saved\r")
    tty.expect(b"\r\nhello from the initramfs\r\n")
    tty.expect(PROMPT)
    confirm(tty, b"test ! -e /data/n6/unsynced", b"n62-unsynced-absent")


def exercise_restricted(raw, workspace):
    image = workspace / "restricted.img"
    volume.create(image)
    mounted = b"[data] mounted /data"
    written = boot(raw, image, "restricted-write", restricted_write, mounted)
    restarted = boot(raw, image, "restricted-read", restricted_read, mounted)
    assert written["image_after"] != written["image_before"]
    assert written["image_after"] == restarted["image_before"] == restarted["image_after"]
    return {"restricted-write": written, "restricted-read": restarted}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("label")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--tree", action="store_true", help="run N5.3 directory, rename and capacity probes")
    mode.add_argument("--restricted", action="store_true", help="run N6.2 launch, sync and restart probes")
    args = parser.parse_args()
    if not re.fullmatch(r"[a-zA-Z0-9_-]+", args.label):
        parser.error("invalid label")
    stage = "n6-raw" if args.restricted else ("n53-raw" if args.tree else "n52-raw")
    raw = ROOT / "docs/v15" / stage / args.label
    raw.mkdir(parents=True, exist_ok=False)
    build = volume.build_arguments() + ["all"]
    with (raw / "build.log").open("wb") as out:
        subprocess.run(build, cwd=ROOT, check=True, stdout=out, stderr=subprocess.STDOUT)
    with tempfile.TemporaryDirectory(prefix="cairn-n52-") as temporary:
        workspace = Path(temporary)
        if args.restricted:
            results = exercise_restricted(raw, workspace)
        else:
            results = exercise(raw, workspace)
            if args.tree:
                results.update(exercise_tree(raw, workspace))
    manifest = {"build": build, "source_sha256": source_hashes(),
                "kernel_sha256": digest(ROOT / volume.BUILD / "kernel.bin"),
                "archive_sha256": digest(ROOT / volume.BUILD / "initramfs.cpio"),
                "boots": results}
    (raw / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")


if __name__ == "__main__":
    main()
