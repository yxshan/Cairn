#!/usr/bin/env python3
"""Run the N5.2 persistence and mount-rejection probes on disposable QEMU disks."""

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


def boot(raw, image, name, probe, marker, configuration=None):
    command = volume.qemu_arguments(image)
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
            tty.send(f"/bin/n52 {probe}\r".encode())
            observed = tty.expect(b"\r\nn52: OK\r\n")
            assert b"n52: FAIL" not in observed
            tty.expect(PROMPT)
            shutdown(tty)
        finally:
            if guest.poll() is None:
                guest.kill()
                guest.wait(timeout=5)
    result = {"qemu": command, "probe": probe, "image_before": before, "image_after": digest(image),
              "qemu_exit_code": guest.returncode}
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


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("label")
    parser.add_argument("--tree", action="store_true", help="run N5.3 directory, rename and capacity probes")
    args = parser.parse_args()
    if not re.fullmatch(r"[a-zA-Z0-9_-]+", args.label):
        parser.error("invalid label")
    raw = ROOT / "docs/v15" / ("n53-raw" if args.tree else "n52-raw") / args.label
    raw.mkdir(parents=True, exist_ok=False)
    build = volume.build_arguments() + ["all"]
    with (raw / "build.log").open("wb") as out:
        subprocess.run(build, cwd=ROOT, check=True, stdout=out, stderr=subprocess.STDOUT)
    with tempfile.TemporaryDirectory(prefix="cairn-n52-") as temporary:
        results = exercise(raw, Path(temporary))
        if args.tree:
            results.update(exercise_tree(raw, Path(temporary)))
    manifest = {"build": build, "source_sha256": source_hashes(),
                "kernel_sha256": digest(ROOT / volume.BUILD / "kernel.bin"),
                "archive_sha256": digest(ROOT / volume.BUILD / "initramfs.cpio"),
                "boots": results}
    (raw / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")


if __name__ == "__main__":
    main()
