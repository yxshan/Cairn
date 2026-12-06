#!/usr/bin/env python3
"""Create an explicit Cairn v1 image or start the data-volume shell."""

import argparse
import os
from pathlib import Path
import shlex
import struct
import subprocess
import tempfile
import zlib

ROOT = Path(__file__).resolve().parents[1]
BUILD = Path("build/data")
SECTOR = 512
SECTORS = 4096
TABLE_SIZE = 32 * 256


def empty_image():
    header = bytearray(SECTOR)
    table = bytearray(TABLE_SIZE)
    struct.pack_into("<8sIIQQIII", header, 0, b"CAIRNFS1", 1, SECTORS, 1, 2, 1, 0, 0)
    struct.pack_into("<QQIIIHBB", table, 0, 1, 0, 0, 0, 0, 0o755, 2, 0)
    crc = zlib.crc32(table, zlib.crc32(header))
    assert crc == 0x4C05DF1B
    struct.pack_into("<I", header, 40, crc)
    return bytes(header) + bytes(table) + bytes(SECTORS * SECTOR - SECTOR - TABLE_SIZE)


def data_path(path):
    # Preserve the final path component for exclusive creation and disallow
    # symlinks that would redirect an existing user volume into build/.
    if (ROOT / "build").resolve() in path.resolve().parents:
        raise ValueError("the data image must be outside build/")
    return path.absolute()


def create(path):
    path = data_path(path)
    # Link the completed file into place atomically. link() rejects any
    # existing target and the temporary file is the only file we clean up.
    with tempfile.NamedTemporaryFile(dir=path.parent, prefix=".cairn-volume-") as draft:
        draft.write(empty_image())
        draft.flush()
        os.fsync(draft.fileno())
        os.link(draft.name, path)


def build_arguments(build=BUILD, *, verbose=False):
    return ["make", "--no-print-directory", f"BUILD={build}", "FAST=1", "N3_SERIAL=2", "DATA_BOOT=1",
            f"KERNEL_LOG={int(verbose)}"]


def qemu_arguments(image, build=BUILD, *, verbose=False):
    command = build_arguments(build, verbose=verbose)
    plan = subprocess.check_output(command + ["-n", "shell-run"], cwd=ROOT, text=True)
    argv = shlex.split(next(line for line in plan.splitlines() if line.startswith("exec qemu-")))[1:]
    drive = argv.index("-drive") + 1
    argv[drive] = "if=none,file=" + str(image).replace(",", ",,") + ",format=raw,id=hd0,cache=writeback"
    return argv


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=["create", "shell"])
    parser.add_argument("image", type=Path)
    parser.add_argument("--verbose", action="store_true", help="show kernel diagnostics in the shell")
    args = parser.parse_args()
    try:
        path = data_path(args.image)
        if args.action == "create":
            create(path)
            print(f"Created {path}")
        else:
            if not path.is_file():
                parser.error(f"data image does not exist: {path}")
            subprocess.run(build_arguments(verbose=args.verbose) + ["--silent", "all"], cwd=ROOT, check=True)
            os.chdir(ROOT)
            argv = qemu_arguments(path, verbose=args.verbose)
            os.execvp(argv[0], argv)
    except (OSError, ValueError, subprocess.CalledProcessError) as err:
        parser.exit(1, f"data volume: {err}\n")


if __name__ == "__main__":
    main()
