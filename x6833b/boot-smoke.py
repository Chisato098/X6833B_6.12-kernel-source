#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Boot a specific X6833B Image.gz in an isolated, diskless AArch64 virt guest."""

import argparse
import gzip
import hashlib
import os
from pathlib import Path
import re
import selectors
import stat
import subprocess
import tempfile
import time


def ramdisk(init, modules):
    archive = bytearray()

    def add(name, mode, contents=b"", major=0, minor=0):
        path = name.encode("ascii") + b"\0"
        fields = (len(archive) + 1, mode, 0, 0, 1, 0, len(contents), 0, 0,
                  major, minor, len(path), 0)
        archive.extend(b"070701" + b"".join(b"%08x" % x for x in fields) + path)
        archive.extend(bytes(-len(archive) % 4))
        archive.extend(contents)
        archive.extend(bytes(-len(archive) % 4))

    for directory in ("dev", "proc", "sys", "lib", "lib/modules"):
        add(directory, stat.S_IFDIR | 0o755)
    add("dev/console", stat.S_IFCHR | 0o600, major=5, minor=1)
    add("init", stat.S_IFREG | 0o755, init)
    for path in modules:
        add("lib/modules/" + path.name, stat.S_IFREG | 0o644, path.read_bytes())
    add("TRAILER!!!", 0)
    archive.extend(bytes(-len(archive) % 512))
    return archive


def make_init(directory, modules):
    source = Path(__file__).with_name("boot-init.c")
    paths = ''.join(f'    "/lib/modules/{p.name}",\n' for p in modules)
    (directory / "modules.h").write_text(
        "static const char *const module_paths[] = {\n" + paths + "    0\n};\n")
    binary = directory / "init"
    subprocess.run(["clang", "--target=aarch64-linux-gnu", "-fuse-ld=lld", "-static",
                    "-nostdlib", "-ffreestanding", "-fno-stack-protector", "-Os", "-Wall",
                    "-Wextra", "-Werror", "-I", str(directory), str(source), "-o", str(binary)],
                   check=True)
    return binary.read_bytes()


def run_guest(qemu, directory, log, timeout):
    command = [qemu, "-machine", "virt,gic-version=3", "-cpu", "max", "-accel", "tcg",
               "-smp", "2", "-m", "1024", "-no-reboot", "-nodefaults", "-nic", "none",
               "-display", "none", "-monitor", "none", "-serial", "stdio",
               "-kernel", str(directory / "Image"), "-initrd", str(directory / "initramfs.cpio"),
               "-append", "console=ttyAMA0,115200 earlycon=pl011,0x9000000 rdinit=/init panic=-1"]
    deadline = time.monotonic() + timeout
    output = bytearray()
    with selectors.DefaultSelector() as events, log.open("xb") as stream, subprocess.Popen(
            command, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT) as guest:
        events.register(guest.stdout, selectors.EVENT_READ)
        try:
            while events.select(max(0, deadline - time.monotonic())):
                block = os.read(guest.stdout.fileno(), 65536)
                if not block:
                    break
                stream.write(block)
                stream.flush()
                output.extend(block)
                if re.search(rb"\nX6833B-QEMU done\r?\n", output[-65580:]):
                    break
                if time.monotonic() >= deadline or len(output) > 8 * 1024 * 1024:
                    break
        finally:
            if guest.poll() is None:
                guest.terminate()
                try:
                    guest.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    guest.kill()
    return output.decode(errors="replace")


def check_log(output, release, modules):
    lines = [line for line in output.splitlines() if line.startswith("X6833B-QEMU ")]
    expected = ["pid=1 arch=aarch64", "uname=" + release, "proc+sysfs mounted"]
    expected.extend("loaded /lib/modules/" + p.name for p in modules)
    expected.append("done")
    if (lines != ["X6833B-QEMU " + s for s in expected]
            or not re.search(r"Linux version " + re.escape(release) + r" ", output)
            or "Run /init as init process" not in output
            or re.search(r"Kernel panic|Oops:|BUG:|Unable to handle kernel|"
                         r"Problem (parsing|loading) in-kernel X\.509", output)):
        raise ValueError("Incomplete boot or kernel/module failure. Inspect the serial log.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("bundle", type=Path, help="verified BSP or development directory")
    parser.add_argument("log", type=Path, help="new serial log file")
    parser.add_argument("--qemu", default="qemu-system-aarch64")
    parser.add_argument("--timeout", type=int, default=180)
    parser.add_argument("--storage", action="store_true", help="also try loading storage.order in the guest")
    args = parser.parse_args()
    root = args.bundle
    release = (root / "kernel.release").read_text().strip()
    image = gzip.decompress((root / "Image.gz").read_bytes())
    if (not re.fullmatch(r"6\.12\.\d+[-\w.+]*x6833b[-\w.+]*", release)
            or image[56:60] != b"ARM\x64" or f"Linux version {release} ".encode() not in image):
        parser.error("expected an X6833B arm64 kernel matching kernel.release")
    modules = []
    if args.storage:
        names = (root / "storage.order").read_text().splitlines()
        if (not names or len(set(names)) != len(names)
                or any(not re.fullmatch(r"[\w.+-]+\.ko", name, re.ASCII) for name in names)):
            parser.error("invalid storage.order")
        modules = [root / "modules" / name for name in names]
    print(f"Testing {release} Image SHA256 {hashlib.sha256(image).hexdigest()}", flush=True)
    with tempfile.TemporaryDirectory() as temp:
        directory = Path(temp)
        (directory / "Image").write_bytes(image)
        (directory / "initramfs.cpio").write_bytes(ramdisk(make_init(directory, modules), modules))
        output = run_guest(args.qemu, directory, args.log, args.timeout)
    for line in output.splitlines():
        if line.startswith("X6833B-QEMU "):
            print(line)
    check_log(output, release, modules)
    print(f"QEMU virt boot passed with {len(modules)} modules. MT6789 hardware and Android remain untested.")


if __name__ == "__main__":
    main()
