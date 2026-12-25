#!/usr/bin/env python3
"""Compare X6833B stock module lists with the modules actually built by Kleaf."""

import argparse
import os
import re
import struct
import subprocess
import sys
from collections import defaultdict
from dataclasses import dataclass
from pathlib import Path


STOCK = Path(__file__).resolve().parent / "stock"
LISTS = ("vendor_boot.load", "vendor_boot.load.recovery", "vendor_dlkm.load")
UFS = {"phy-mtk-ufs.ko", "ufs-mediatek-mod.ko", "ufs-mediatek-dbg.ko"}
MODULE_NAME = re.compile(r"[a-zA-Z0-9_.+-]+")


@dataclass(frozen=True)
class Module:
    path: Path
    vermagic: str
    depends: tuple[str, ...]

    @property
    def release(self):
        return self.vermagic.split()[0]


def module_name(name):
    return name.removesuffix(".ko").replace("-", "_")


def read_list(name):
    names = (STOCK / name).read_text().splitlines()
    if not names or len(set(names)) != len(names):
        raise ValueError(f"{name} is empty or contains duplicate names")
    if any(not re.fullmatch(r"[a-zA-Z0-9_.+-]+\.ko", module) for module in names):
        raise ValueError(f"{name} contains an invalid module name")
    return names


def read_module(path):
    with path.open("rb") as stream:
        header = stream.read(20)
    if (len(header) != 20 or header[:6] != b"\x7fELF\x02\x01"
            or struct.unpack_from("<HH", header, 16) != (1, 183)):
        return None
    result = subprocess.run(
        ["readelf", "-W", "-p", ".modinfo", str(path)], check=True,
        capture_output=True, text=True, env={**os.environ, "LC_ALL": "C"},
    )
    info = dict(re.findall(r"^\s*\[\s*[0-9a-fA-F]+\]\s+(name|vermagic|depends)=(.*)$",
                           result.stdout, re.MULTILINE))
    name = module_name(path.name)
    vermagic = info.get("vermagic", "")
    if info.get("name") != name or not re.match(r"6\.12\.\d+\S*(?:\s|$)", vermagic):
        return None
    if "depends" not in info:
        raise ValueError(f"{path}: missing depends in .modinfo")
    depends = tuple(module_name(dep) for dep in info["depends"].split(",") if dep)
    if any(not MODULE_NAME.fullmatch(dep) for dep in depends):
        raise ValueError(f"{path}: invalid dependency name")
    return Module(path, vermagic, depends)


def inventory(roots):
    modules = defaultdict(list)
    scanned = set()
    for root in roots:
        for path in sorted(root.rglob("*.ko")):
            if "unstripped" in path.relative_to(root).parts or path.resolve() in scanned:
                continue
            scanned.add(path.resolve())
            mod = read_module(path)
            if mod is not None:
                modules[module_name(path.name)].append(mod)
    return modules


def dependency_order(roots, modules, vermagic):
    """Return module names in dependency order and problems found in the graph."""
    visiting, visited, problems = set(), set(), set()
    order = []

    def visit(name, parent):
        if name in visiting:
            problems.add(f"{parent}: dependency cycle through {name}")
            return
        if name in visited:
            return
        candidates = modules.get(name, ())
        matching = [mod for mod in candidates if mod.vermagic == vermagic]
        if not matching:
            why = "different vermagic" if candidates else "missing from build outputs"
            problems.add(f"{parent}: {name}: {why}")
            return
        dependencies = {frozenset(mod.depends) for mod in matching}
        if len(dependencies) != 1:
            problems.add(f"{name}: built copies disagree on dependencies")
            return
        visiting.add(name)
        for dep in sorted(matching[0].depends):
            visit(dep, name)
        visiting.remove(name)
        visited.add(name)
        order.append(name)

    for name in roots:
        visit(name, "UFS")
    return order, sorted(problems)


def compare_load_order(stock, order, modules, vermagic):
    positions = {module_name(name): i for i, name in enumerate(stock)}
    absent = [name for name in order if name not in positions]
    inversions = []
    for name in order:
        if name not in positions:
            continue
        mod = next(mod for mod in modules[name] if mod.vermagic == vermagic)
        for dep in mod.depends:
            if dep in positions and positions[dep] > positions[name]:
                inversions.append(f"{name} before {dep}")
    return absent, inversions


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("dist", type=Path, nargs="?")
    parser.add_argument("--in-tree", type=Path, action="append", default=[])
    parser.add_argument("--check-inventory", action="store_true")
    args = parser.parse_args()
    if args.check_inventory == (args.dist is not None):
        parser.error("supply either --check-inventory or a BSP dist directory")
    if args.check_inventory and args.in_tree:
        parser.error("--in-tree requires a BSP dist directory")

    lists = {name: read_list(name) for name in LISTS}
    for name, modules in lists.items():
        print(f"{name}: {len(modules)} stock entries")
    if any(not UFS.issubset(lists[name]) for name in LISTS[:2]):
        parser.error("stock boot and recovery inventories must both contain the UFS stack")
    if args.check_inventory:
        return 0
    roots = [args.dist, *args.in_tree]
    for root in roots:
        if not root.is_dir():
            parser.error(f"missing BSP output directory: {root}")

    modules = inventory(roots)
    found = {name: [mod for mod in modules[module_name(name)] if mod.path.name == name]
             for name in set().union(*lists.values())}
    releases = {mod.release for candidates in found.values() for mod in candidates}
    print("\nARM64 kernel releases from module vermagic:", ", ".join(sorted(releases)) or "none")
    if len(releases) != 1:
        print("Expected all matched BSP modules to use one kernel release.", file=sys.stderr)
    print("\nMT6789 UFS stack:")
    for name in sorted(UFS):
        print(f"  {name}: {', '.join(str(mod.path) for mod in found[name]) or 'missing'}")
    magics = {mod.vermagic for name in UFS for mod in found[name]}
    if len(magics) == 1:
        vermagic = next(iter(magics))
        order, problems = dependency_order(sorted(map(module_name, UFS)), modules, vermagic)
    else:
        order = []
        problems = ["Expected one common vermagic for the UFS modules."]
    print("\nUFS hard dependencies from built .modinfo:")
    for problem in problems:
        print(f"  {problem}")
    if not problems:
        print(f"  Dependency order: {', '.join(order)}")
        for name in LISTS[:2]:
            additional, inversions = compare_load_order(lists[name], order, modules, vermagic)
            print(f"  {name} lacks these dependency load entries: {', '.join(additional) or 'none'}")
            print(f"  {name} lists consumers before dependencies: {', '.join(inversions) or 'none'}")
    for name, modules in lists.items():
        matches = [module for module in modules if found[module]]
        print(f"\n{name}: {len(matches)}/{len(modules)} exact filename matches")
        for module in modules:
            if not found[module]:
                print(f"  missing: {module}")
    print("\nThis checks module metadata; symbol versions, probe order and hardware still require validation.")
    return int(len(releases) != 1 or not all(found[name] for name in UFS) or bool(problems))


if __name__ == "__main__":
    sys.exit(main())
