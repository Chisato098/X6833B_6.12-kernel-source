#!/usr/bin/env python3
"""Compare X6833B stock module lists with the modules actually built by Kleaf."""

import argparse
import ast
import gzip
import hashlib
import os
import re
import shutil
import struct
import subprocess
import sys
from collections import defaultdict
from dataclasses import dataclass
from pathlib import Path


STOCK = Path(__file__).resolve().parent / "stock"
LISTS = ("vendor_boot.load", "vendor_boot.load.recovery", "vendor_dlkm.load")
UFS = {"phy-mtk-ufs.ko", "ufs-mediatek-mod.ko", "ufs-mediatek-dbg.ko"}
# DT providers are implicit: they need not appear in the consumer's .modinfo.
STORAGE_ROOTS = (
    "clk-common", "clk-mt6789", "pinctrl-mtk-v2", "pinctrl-mt6789",
    "reset-ti-syscon", "mtk-scpsys", "mtk-scpsys-mt6789", "mtk-pmic-wrap",
    "mt6397", "mt6358-regulator", "phy-mtk-ufs", "rpmb", "ufs-mediatek-dbg",
    "ufs-mediatek-mod",
)
# V908 mounts /, /vendor, /vendor_dlkm and /odm_dlkm as EROFS, /metadata as
# ext4 and /data as compressed F2FS with inline encryption and fs-verity.
BOOT_CONFIG = (
    "ARM64", "MODULES", "MODVERSIONS", "BLK_DEV_INITRD", "RD_LZ4", "EFI_PARTITION",
    "SCSI", "BLK_DEV_SD", "SCSI_UFSHCD", "SCSI_UFSHCD_PLATFORM", "SCSI_UFS_CRYPTO",
    "BLK_DEV_DM", "DM_VERITY", "DM_DEFAULT_KEY", "BLK_INLINE_ENCRYPTION", "FS_ENCRYPTION",
    "FS_ENCRYPTION_INLINE_CRYPT", "FS_VERITY", "EROFS_FS", "EROFS_FS_SECURITY", "EROFS_FS_ZIP",
    "EXT4_FS", "EXT4_FS_SECURITY", "F2FS_FS", "F2FS_FS_SECURITY", "F2FS_FS_COMPRESSION",
)
DEVELOPMENT_ROOTS = ("flashlight", "flashlights-aw36515", "nfc_i2c")
BOARD_ROOTS = DEVELOPMENT_ROOTS + ("panel-x6833b", "x6833b-nvt")
BOARD_COMPATIBLES = {
    "flashlight": ("mediatek,flashlight_core",),
    "flashlights_aw36515": ("awinic,aw36515", "mediatek,flashlights_aw36515"),
    "nfc_i2c": ("nxp,pn544",),
    "x6833b_nvt": ("infinix,x6833b-nvt",),
    "panel_x6833b": ("nt36672e,fhdp,dsi,vdo,hx,hx,120hz,x6833b",
                     "ili7807s,fhdp,dsi,vdo,txd,boe,120hz,x6833b", "infinix,x6833b-lcd-bias"),
}
MODULE_NAME = re.compile(r"[a-zA-Z0-9_.+-]+")


@dataclass(frozen=True)
class Module:
    path: Path
    vermagic: str
    depends: tuple[str, ...]
    aliases: tuple[str, ...] = ()
    firmware: tuple[str, ...] = ()
    softdeps: tuple[str, ...] = ()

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
    aliases = re.findall(r"^\s*\[\s*[0-9a-fA-F]+\]\s+alias=(.*)$", result.stdout, re.MULTILINE)
    firmware = re.findall(r"^\s*\[\s*[0-9a-fA-F]+\]\s+firmware=(.*)$", result.stdout, re.MULTILINE)
    softdeps = re.findall(r"^\s*\[\s*[0-9a-fA-F]+\]\s+softdep=(.*)$", result.stdout, re.MULTILINE)
    return Module(path, vermagic, depends, tuple(aliases), tuple(firmware), tuple(softdeps))


def check_board_bindings(selected):
    for mod in selected:
        name = module_name(mod.path.name)
        for compatible in BOARD_COMPATIBLES.get(name, ()):
            if f"of:N*T*C{compatible}" not in mod.aliases:
                raise ValueError(f"{mod.path.name}: missing DT alias for {compatible}")
        if name == "x6833b_nvt" and (mod.firmware != ("novatek_ts_fw.bin",) or
                                     "spi:x6833b-nvt" not in mod.aliases):
            raise ValueError(f"{mod.path.name}: unexpected HX firmware or SPI alias")
        if name == "panel_x6833b" and "mtk_panel_ext" not in mod.depends:
            raise ValueError(f"{mod.path.name}: missing MediaTek panel extension dependency")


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


def dependency_order(roots, modules, vermagic, group="UFS"):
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
        visit(name, group)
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


def signed_gki_paths():
    # Keep a single list of base-module overrides in the actual Kleaf rule.
    rule = STOCK.parents[1] / "build/bazel_mgk_rules/mgk.bzl"
    source = rule.read_text().split("_X6833B_ACK_BASE_MODULES = ", 1)[1].split("\n]", 1)[0]
    paths = ast.literal_eval(source + "\n]")
    if not paths or len(paths) != len(set(paths)):
        raise ValueError("missing or duplicate signed GKI paths")
    return paths


def choose_module(name, modules, magic):
    matches = [mod for mod in modules[name] if mod.vermagic == magic]
    if not matches:
        raise ValueError(f"{name}: no module with vermagic {magic!r}")
    if len(matches) > 1 and len({hashlib.sha256(mod.path.read_bytes()).digest()
                                 for mod in matches}) != 1:
        raise ValueError(f"{name}: refusing ambiguous modules with different contents")
    return matches[0]


def check_group(label, roots, modules, magic, versions, bundle):
    from module_abi import check_versions

    order, errors = dependency_order(map(module_name, roots), modules, magic, label)
    if errors:
        raise ValueError("\n".join(errors))
    selected = [choose_module(name, modules, magic) for name in order]
    if label == "board":
        check_board_bindings(selected)
    count, errors = check_versions(selected, versions)
    if errors:
        raise ValueError(f"{label}: {len(errors)} ABI errors\n" + "\n".join(errors[:80]))
    print(f"{label}: {len(selected)} modules, {count} matching symbol versions")
    (bundle / f"{label}.order").write_text("".join(f"{m.path.name}\n" for m in selected))


def check_mtk_socinfo(modules, magic):
    # V908's driver uses the DT name. A same-named in-tree module instead
    # reads NVMEM on other SoCs and must never silently replace the DDK one.
    module = choose_module("mtk_socinfo", modules, magic)
    if b"model-external-name\x00" not in module.path.read_bytes():
        raise ValueError(f"{module.path}: expected the MediaTek DDK model-external-name driver")


def check_boot_config(config):
    required = {f"CONFIG_{key}=y" for key in BOOT_CONFIG}
    missing = sorted(required.difference(config))
    if missing:
        raise ValueError("missing built-in V908 options: " + ", ".join(missing))


def check_image(path, release, cert):
    with gzip.open(path, "rb") as stream:
        image = stream.read()
    if image[56:60] != b"ARM\x64" or f"Linux version {release} ".encode() not in image:
        raise ValueError(f"{path} is not an arm64 kernel for {release}")
    if not cert or cert not in image:
        raise ValueError(f"{path} does not contain the module certificate")


def check_development(dist):
    from module_abi import check_versions, read_symvers, verify_signatures

    modules = inventory([dist / "modules"])
    release = (dist / "kernel.release").read_text().strip()
    magics = {m.vermagic for group in modules.values() for m in group}
    roots = list(map(module_name, DEVELOPMENT_ROOTS))
    if (len(magics) != 1 or not next(iter(magics)).startswith(release + " ")
            or set(roots) != modules.keys()):
        raise ValueError("development module inventory or vermagic differs from the selected build")
    magic = next(iter(magics))
    order, errors = dependency_order(roots, modules, magic, "development")
    if errors:
        raise ValueError("\n".join(errors))
    selected = [choose_module(name, modules, magic) for name in order]
    check_board_bindings(selected)
    count, errors = check_versions(selected, read_symvers(dist / "kernel.Module.symvers"))
    if errors:
        raise ValueError("\n".join(errors))
    cert = (dist / "module-cert.x509").read_bytes()
    check_image(dist / "Image.gz", release, cert)
    check_boot_config((dist / "kernel.config").read_text().splitlines())
    verify_signatures([m.path for m in selected], cert)
    print(f"{release}: {len(selected)} signed development modules, {count} matching symbol versions")


def bundle_bsp(dist, stage, modules, magic, lists, bundle):
    from module_abi import kernel_certificate, read_symvers, verify_signatures

    release = magic.split()[0]
    if "x6833b-bsp" not in release or "modversions" not in magic.split():
        raise ValueError(f"expected an X6833B BSP with symbol versions: {magic}")
    bases = list(dist.rglob("vmlinux.symvers"))
    if len(bases) != 1:
        raise ValueError(f"expected exactly one base kernel vmlinux.symvers: {bases}")
    base = bases[0].parent
    cert = kernel_certificate(base / "vmlinux", base / "System.map")
    bundle.mkdir(parents=True, exist_ok=False)
    (bundle / "module-cert.x509").write_bytes(cert)
    check_image(base / "Image.gz", release, cert)
    check_boot_config((base / "kernel_aarch64_dot_config").read_text().splitlines())
    signed = [stage / "lib/modules" / release / "kernel" / path for path in signed_gki_paths()]
    for path in signed:
        mod = read_module(path)
        if mod is None or mod.vermagic != magic:
            raise ValueError(f"{path}: expected a matching signed arm64 module")
    verify_signatures(signed, cert)
    print(f"GKI: {len(signed)} staged signatures verified against the base kernel certificate")
    versions = read_symvers(bases[0])
    (bundle / "kernel.release").write_text(release + "\n")
    for filename in ("Image.gz", "vmlinux.symvers", "modules.builtin", "modules.builtin.modinfo"):
        shutil.copyfile(base / filename, bundle / filename)
    shutil.copyfile(base / "kernel_aarch64_dot_config", bundle / "kernel.config")
    shutil.copyfile(STOCK.parent / "board-modules.rev", bundle / "board-modules.rev")
    check_group("storage", STORAGE_ROOTS, modules, magic, versions, bundle)
    check_mtk_socinfo(modules, magic)
    check_group("board", (*BOARD_ROOTS, "mtk-socinfo"), modules, magic, versions, bundle)
    # These are coverage reports for review. A matching name alone does not qualify a driver.
    for name, stock in lists.items():
        roots = [module_name(m) for m in stock if any(c.vermagic == magic for c in modules.get(module_name(m), ()))]
        order, issues = dependency_order(roots, modules, magic, name)
        (bundle / f"{name}.missing").write_text("".join(f"{m}\n" for m in stock if module_name(m) not in roots))
        if issues:
            print(f"{name}: unresolved metadata dependencies: {', '.join(issues)}")
            continue
        selected = [choose_module(item, modules, magic) for item in order]
        (bundle / f"{name}.candidates").write_text("".join(f"{m.path.name}\n" for m in selected))
        print(f"{name}: {len(roots)} available roots, {len(order)} including dependencies")
    dest = bundle / "modules"
    dest.mkdir()
    for name in sorted(modules):
        if any(mod.vermagic == magic for mod in modules[name]):
            mod = choose_module(name, modules, magic)
            shutil.copyfile(mod.path, dest / mod.path.name)
    (bundle / "README.txt").write_text(
        "X6833B MediaTek BSP for offline analysis only. No boot images.\n"
        "storage.order covers UFS and DT providers; board.order covers selected board drivers.\n"
        "*.candidates are filename and dependency comparisons. Do not use them as modules.load.\n"
        "Device probing, ramdisk placement, vendor ABI and hardware testing remain pending.\n")
    print(f"Retained {len(list(dest.iterdir()))} modules for {release} in the offline BSP bundle.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("dist", type=Path, nargs="?")
    parser.add_argument("--in-tree", type=Path, action="append", default=[])
    parser.add_argument("--check-inventory", action="store_true")
    parser.add_argument("--bundle", type=Path, help="Verify ABI and signatures and retain BSP outputs for offline analysis")
    parser.add_argument("--development", action="store_true", help="Check only the signed development artifacts")
    args = parser.parse_args()
    if args.check_inventory == (args.dist is not None):
        parser.error("supply either --check-inventory or a BSP dist directory")
    if args.development:
        if args.in_tree or args.bundle or args.check_inventory:
            parser.error("--development requires just the development dist directory")
        check_development(args.dist)
        return 0
    if (args.check_inventory and args.in_tree) or (args.bundle and len(args.in_tree) != 1):
        parser.error("--bundle requires a BSP dist directory and one --in-tree staging directory")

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
    for name, stock in lists.items():
        matches = [module for module in stock if found[module]]
        print(f"\n{name}: {len(matches)}/{len(stock)} exact filename matches")
        for module in stock:
            if not found[module]:
                print(f"  missing: {module}")
    if len(releases) != 1 or not all(found[name] for name in UFS) or problems:
        return 1
    if args.bundle:
        bundle_bsp(args.dist, args.in_tree[0], modules, vermagic, lists, args.bundle)
    else:
        print("\nMetadata only. Use --bundle to check the storage and board ABI and staged signatures.")
    print("Probe order and hardware still require validation.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
