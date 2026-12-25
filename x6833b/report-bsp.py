#!/usr/bin/env python3
"""Compare X6833B stock module lists with the modules actually built by Kleaf."""

import argparse
import re
import struct
import sys
from collections import defaultdict
from pathlib import Path


STOCK = Path(__file__).resolve().parent / "stock"
LISTS = ("vendor_boot.load", "vendor_boot.load.recovery", "vendor_dlkm.load")
UFS = {"phy-mtk-ufs.ko", "ufs-mediatek-mod.ko", "ufs-mediatek-dbg.ko"}
RELEASE = re.compile(rb"vermagic=(6\.12\.[^\x00\s]+)")


def read_list(name):
    names = (STOCK / name).read_text().splitlines()
    if not names or len(set(names)) != len(names):
        raise ValueError(f"{name} is empty or contains duplicate names")
    if any(not re.fullmatch(r"[a-zA-Z0-9_.+-]+\.ko", module) for module in names):
        raise ValueError(f"{name} contains an invalid module name")
    return names


def inventory(dist, names):
    modules = defaultdict(list)
    for path in sorted(dist.rglob("*.ko")):
        if path.name not in names or "unstripped" in path.relative_to(dist).parts:
            continue
        data = path.read_bytes()
        if len(data) < 20 or data[:6] != b"\x7fELF\x02\x01" or struct.unpack_from("<H", data, 18)[0] != 183:
            continue
        release = RELEASE.search(data)
        if release:
            modules[path.name].append((path.relative_to(dist), release[1].decode()))
    return modules


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("dist", type=Path, nargs="?")
    parser.add_argument("--check-inventory", action="store_true")
    args = parser.parse_args()
    if args.check_inventory == (args.dist is not None):
        parser.error("supply either --check-inventory or a BSP dist directory")

    lists = {name: read_list(name) for name in LISTS}
    for name, modules in lists.items():
        print(f"{name}: {len(modules)} stock entries")
    if any(not UFS.issubset(lists[name]) for name in LISTS[:2]):
        parser.error("stock boot and recovery inventories must both contain the UFS stack")
    if args.check_inventory:
        return 0
    if not args.dist.is_dir():
        parser.error(f"missing MediaTek dist directory: {args.dist}")

    found = inventory(args.dist, set().union(*lists.values()))
    releases = {release for candidates in found.values() for _, release in candidates}
    print("\nARM64 kernel releases from module vermagic:", ", ".join(sorted(releases)) or "none")
    if len(releases) != 1:
        print("Expected all matched BSP modules to use one kernel release.", file=sys.stderr)
    print("\nMT6789 UFS stack:")
    for name in sorted(UFS):
        print(f"  {name}: {', '.join(str(path) for path, _ in found[name]) or 'missing'}")
    for name, modules in lists.items():
        matches = [module for module in modules if found[module]]
        print(f"\n{name}: {len(matches)}/{len(modules)} exact filename matches")
        for module in modules:
            if not found[module]:
                print(f"  missing: {module}")
    print("\nFilename and vermagic matches require ABI, dependency and hardware validation.")
    return int(len(releases) != 1 or not all(found[name] for name in UFS))


if __name__ == "__main__":
    sys.exit(main())
