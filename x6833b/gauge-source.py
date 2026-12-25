#!/usr/bin/env python3
"""Emit the portable fuel-gauge data from a stock X6833B base DTB."""

import argparse
import hashlib
import re
import subprocess
from pathlib import Path


def fdt(*args):
    return subprocess.check_output(["fdtget", *map(str, args)], text=True).strip()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("stock_dtb", type=Path)
    args = parser.parse_args()
    dtb = args.stock_dtb
    gauge = fdt(dtb, "/__symbols__", "mtk_gauge")
    if not gauge.startswith("/soc/pwrap@10026000/mt6366/"):
        parser.error(f"unexpected gauge path: {gauge}")

    # Keep the 6.12 phandles, I/O setup and charger binding.
    bindings = {"compatible", "bootmode", "io-channels", "io-channel-names",
                "nvmem-cells", "nvmem-cell-names", "charger", "phandle"}
    props = {
        name: [int(value, 16) for value in fdt("-t", "x", dtb, gauge, name).split()]
        for name in fdt("-p", dtb, gauge).splitlines()
        if name not in bindings
    }
    profiles = [name for name in props if re.fullmatch(r"battery\d+_profile_t\d+", name)]
    if not profiles:
        parser.error("stock DTB has no battery profiles")
    for name in profiles:
        rows = props[f"{name}_num"][0]
        cols = props[f"{name}_col"][0]
        if not 3 <= cols <= 8 or rows * cols != len(props[name]):
            parser.error(f"invalid profile dimensions for {name}")

    digest = hashlib.sha256(dtb.read_bytes()).hexdigest()
    print(f"/* X6833B stock vendor_boot base DTB SHA-256: {digest} */")
    print("&mtk_gauge {")
    for name, values in props.items():
        if len(values) <= 8:
            print(f"\t{name} = <{' '.join(f'0x{v:x}' for v in values)}>;")
        else:
            print(f"\t{name} = <")
            for pos in range(0, len(values), 8):
                print("\t\t" + " ".join(f"0x{v:x}" for v in values[pos:pos + 8]))
            print("\t>;")
    print("};")


if __name__ == "__main__":
    main()
