#!/usr/bin/env python3
"""Run the v16.1 workspace probes from a real QEMU serial shell."""

import argparse
import json
from pathlib import Path
import re
import shlex
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "v15"))
from data_volume import boot, confirm, digest, volume
from interactive import PROMPT, ROOT, source_hashes

BUILD = Path("build/workspace")
WORKSPACE = b"/bin/cairn-workspace"
A = b"/data/a"
B = b"/data/b"
BAD = b"/data/bad.ws"
A_CONFIG = A + b"/copy.ws"
B_CONFIG = B + b"/copy.ws"
A_RESULTS = A + b"/results"
B_RESULTS = B + b"/results"


def manifest(input_path, output_dir, *, tool=b"copy", version=b"1"):
    return b"version=" + version + b"\\ntool=" + tool + b"\\ninput=" + input_path + b"\\noutput_dir=" + output_dir


def shell_string(text):
    return shlex.quote(text.decode()).encode()


def write(tty, path, printf_format):
    confirm(tty, b"printf " + shell_string(printf_format) + b" > " + path, b"fixture-ready")


def prepare(tty):
    confirm(tty, b"/bin/busybox mkdir " + A + b" " + B + b" " + A_RESULTS + b" " + B_RESULTS, b"dirs-ready")
    write(tty, A + b"/input.txt", b"apple\\n")
    write(tty, B + b"/input.txt", b"banana\\n")
    write(tty, A_CONFIG, manifest(A + b"/input.txt", A_RESULTS) + b"\\n")
    write(tty, B_CONFIG, manifest(B + b"/input.txt", B_RESULTS))


def command(tty, command_bytes, observed):
    tty.send(command_bytes + b"\r")
    tty.expect(observed)
    tty.expect(PROMPT)


def absent(tty, path):
    confirm(tty, b"test ! -e " + path, b"absent")


def inspect(tty, config, directory, out_dir):
    tty.send(WORKSPACE + b" inspect " + config + b"\r")
    tty.expect(b"\r\nTool /bin/busybox cat\r\n")
    tty.expect(b'Input (read) "' + directory + b'/input.txt"\r\n')
    tty.expect(b'Output directory "' + out_dir + b'"\r\n')
    tty.expect(b"Diagnostics (write) fd 2\r\n")
    tty.expect(PROMPT)


def invoke(tty, config, name, reply, observed, *, suffix=b""):
    tty.send(WORKSPACE + b" run " + config + b" " + name + suffix + b"\r")
    tty.expect(b"Type yes to run: ")
    tty.send(reply)
    tty.expect(observed)
    tty.expect(PROMPT)


def output_bytes(tty, path, contents):
    command(tty, b"/bin/busybox cat " + path, b"\r\n" + contents + b"\r\n")


def check_results(tty):
    inspect(tty, A_CONFIG, A, A_RESULTS)
    inspect(tty, B_CONFIG, B, B_RESULTS)
    confirm(tty, b'test -z "$(/bin/busybox ls -A ' + A_RESULTS + b')" && test -z "$(/bin/busybox ls -A '
            + B_RESULTS + b')"', b"previews-unmodified")
    for config, directory, contents in ((A_CONFIG, A_RESULTS, b"apple"), (B_CONFIG, B_RESULTS, b"banana")):
        invoke(tty, config, b"result.txt", b"yes\r", b'Result written "' + directory + b'/result.txt"')
        output_bytes(tty, directory + b"/result.txt", contents)
    command(tty, b"/bin/cairn-run /bin/busybox cat " + B + b"/input.txt < " + A + b"/input.txt > /v161-denied",
            b"can't open '/data/b/input.txt': Permission denied")
    confirm(tty, b"test ! -s /v161-denied", b"foreign-input-denied")


def check_confirmation(tty):
    for name, reply in ((b"declined.txt", b"n\r"), (b"inexact.txt", b"yes again\r"), (b"eof.txt", b"\x04")):
        invoke(tty, A_CONFIG, name, reply, b"\r\nRun cancelled\r\n")
        absent(tty, A_RESULTS + b"/" + name)
    no_terminal = b"Run requires a foreground console"
    command(tty, b"printf 'yes\\n' | " + WORKSPACE + b" run " + A_CONFIG + b" pipe.txt", no_terminal)
    absent(tty, A_RESULTS + b"/pipe.txt")
    tty.send(b"printf 'yes\\n' > /v161-reply\r")
    tty.expect(PROMPT)
    command(tty, WORKSPACE + b" run " + A_CONFIG + b" redirected.txt < /v161-reply", no_terminal)
    absent(tty, A_RESULTS + b"/redirected.txt")
    command(tty, WORKSPACE + b" run " + A_CONFIG + b" ../outside.txt", b"Invalid result name or path")
    absent(tty, A + b"/outside.txt")
    invoke(tty, A_CONFIG, b"result.txt", b"yes\r", b"Result already exists")
    output_bytes(tty, A_RESULTS + b"/result.txt", b"apple")


def check_manifest_errors(tty):
    valid = manifest(A + b"/input.txt", A_RESULTS)
    invalid = (
        manifest(A + b"/input.txt", A_RESULTS, version=b"2"),
        valid + b"\\nversion=1",
        valid + b"\\nflags=extra",
        valid + b"\\n\\000hidden",
        manifest(A + b"/input\\033.txt", A_RESULTS),
        manifest(b"input.txt", A_RESULTS),
        manifest(A + b"/input.txt", A_RESULTS, tool=b"arbitrary"),
        b"version=1\\ntool=copy",
    )
    for contents in invalid:
        write(tty, BAD, contents)
        command(tty, WORKSPACE + b" inspect " + BAD, b"Invalid workspace manifest")
    write(tty, BAD, b"version=1\\ntool=copy\\ninput=/")
    block = b"p" * 120
    confirm(tty, b"for i in 1 2 3; do printf " + block + b" >> " + BAD + b"; done", b"long-field")
    confirm(tty, b"printf " + shell_string(b"\\noutput_dir=" + A_RESULTS + b"\\n") + b" >> " + BAD, b"tail")
    command(tty, WORKSPACE + b" inspect " + BAD, b"Invalid workspace manifest")
    write(tty, BAD, valid)
    confirm(tty, b"for i in 1 2 3 4 5 6 7 8 9; do printf " + block + b" >> " + BAD + b"; done", b"long-file")
    command(tty, WORKSPACE + b" run " + BAD + b" invalid.txt", b"Invalid workspace manifest")
    absent(tty, A_RESULTS + b"/invalid.txt")
    write(tty, BAD, manifest(A + b"/missing", A_RESULTS))
    command(tty, WORKSPACE + b" run " + BAD + b" missing.txt", b"Cannot open regular input file")
    absent(tty, A_RESULTS + b"/missing.txt")


def check_launch_failures(tty):
    invoke(tty, A_CONFIG, b"launch-fails.txt", b"yes\r",
           b'Launch failed. Result left at "/data/a/results/launch-fails.txt"', suffix=b" 2>&-")
    confirm(tty, b"test -f " + A_RESULTS + b"/launch-fails.txt && test ! -s " + A_RESULTS + b"/launch-fails.txt",
            b"empty-after-launch-failure")
    write(tty, BAD, manifest(b"/bin/busybox", A_RESULTS))
    invoke(tty, BAD, b"tool-fails.txt", b"yes\r",
           b'Tool failed. Partial result may remain at "/data/a/results/tool-fails.txt"')
    confirm(tty, b"test -s " + A_RESULTS + b"/tool-fails.txt", b"partial-after-tool-failure")
    invoke(tty, A_CONFIG, b"after-failure.txt", b"yes\r", b'Result written "/data/a/results/after-failure.txt"')
    output_bytes(tty, A_RESULTS + b"/after-failure.txt", b"apple")


def exercise(tty):
    prepare(tty)
    check_results(tty)
    check_confirmation(tty)
    check_manifest_errors(tty)
    check_launch_failures(tty)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("label")
    args = parser.parse_args()
    if not re.fullmatch(r"[a-zA-Z0-9_-]+", args.label):
        parser.error("invalid label")
    raw = ROOT / "docs/v16/raw" / args.label
    raw.mkdir(parents=True, exist_ok=False)
    build = volume.build_arguments(BUILD) + ["all"]
    with (raw / "build.log").open("w") as out:
        subprocess.run(build, cwd=ROOT, stdout=out, stderr=subprocess.STDOUT, check=True)
    with tempfile.TemporaryDirectory(prefix="cairn-v161-") as directory:
        image = Path(directory) / "workspace.img"
        volume.create(image)
        result = boot(raw, image, "workspace", exercise, b"[data] mounted /data", build=BUILD)
    report = {"build": build, "source_sha256": source_hashes(),
              "kernel_sha256": digest(ROOT / BUILD / "kernel.bin"),
              "archive_sha256": digest(ROOT / BUILD / "initramfs.cpio"),
              "boot": result}
    (raw / "manifest.json").write_text(json.dumps(report, indent=2) + "\n")


if __name__ == "__main__":
    main()
