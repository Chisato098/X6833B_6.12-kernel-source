#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Reproduce a TEST9 development bundle without editing boot or vendor_boot."""
import argparse
import gzip
import hashlib
import json
from pathlib import Path
import re
import runpy
import shutil
import struct
import subprocess
import sys
import tempfile

from build import BOARD, REPORT, VCU_PROVIDERS, image_btf
from guest import check_tfa

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
from module_abi import SIGNATURE, module_export_records, module_versions, verify_signatures

REPACK = runpy.run_path(str(HERE.parent / 'recovery/test8/rebuild.py'))
BOOT_SHA = '6dd012c5bab2d720396d93278cb63ffef2a9d050fe3e0b297245ba23ba66065b'
VENDOR_SHA = 'e431b3cdcef11b0bf2ca5ffd4a8811f368768e58456aa923f437bb449c1e421d'
IMAGE_SHA = '29933aa28f70b02f7f925c7df77f962c02491df83d95137ebc3d2dd93590f089'
CERT_SHA = '0982a089bc4201d01f76b41d709fe5045a281fb4631cf0ab16a57b576539dc66'
SYM_SHA = 'eb16214f1553d260c06d4e768d74ef90dd7fe966830bb9eb6f566f567bfe2e0d'
KERNEL_ID = '79ccd7a1bd7024a859a16a5a68693f6c9b298723'
MMC_ID = '349e85047c4641090aaa25a00a2994927c989e93'
NOTE = struct.pack('<III4s', 4, 20, 3, b'GNU\0')
REPLACED = {'tkv.ko', 'mtk_charger_framework.ko', 'zram.ko'}


def sha(data):
    return hashlib.sha256(data).hexdigest()


def require(valid, message):
    if not valid:
        raise ValueError(message)


def check_symvers(image, text):
    """Validate the packed PREL32 ksymtab names, namespaces, GPL class and CRCs.

    The GKI binary lacks an ELF section header. For this 6.12 link layout
    the two sorted ksymtabs are followed immediately by both sorted CRC
    tables. Require one and only one full match, including every string.
    """
    groups = {'EXPORT_SYMBOL': [], 'EXPORT_SYMBOL_GPL': []}
    seen = set()
    for line in text.splitlines():
        crc, name, owner, kind, *ns = line.split()
        require(owner == 'vmlinux' and kind in groups and len(ns) <= 1 and name not in seen,
                'unexpected symvers record')
        seen.add(name)
        groups[kind].append((name, ns[0] if ns else '', int(crc, 16)))
    rows = [row for group in groups.values() for row in sorted(group)]
    crcs = b''.join(struct.pack('<I', crc) for name, ns, crc in rows)
    require(all(groups.values()) and image.count(crcs) == 1, 'CRC tables differ or are ambiguous')
    at = image.index(crcs)
    first = at - 12 * len(rows)
    require(first >= 0 and first % 4 == 0, 'invalid PREL32 export region')
    for idx, (name, ns, _) in enumerate(rows):
        pos = first + 12 * idx
        _, name_rel, ns_rel = struct.unpack_from('<iii', image, pos)
        for start, value in ((pos + 4 + name_rel, name), (pos + 8 + ns_rel, ns)):
            require(at + len(crcs) <= start < len(image) and
                    image.startswith(value.encode('ascii') + b'\0', start),
                    f'export identity mismatch: {name}')
    return {'ksymtab_offset': first, 'kcrctab_offset': at, 'crcs_sha256': sha(crcs),
            'counts': {kind: len(group) for kind, group in groups.items()}}


def certificate(image):
    # Read the pinned public X.509 certificate from the unmodified Image.
    found = []
    for tag in re.finditer(b'\x30\x82..\x30\x82..\xa0\x03\x02\x01\x02', image, re.S):
        offset = tag.start()
        size = 4 + int.from_bytes(image[offset + 2:offset + 4], 'big')
        der = image[offset:offset + size]
        if sha(der) == CERT_SHA:
            found.append(der)
    require(len(found) == 1, 'TEST9 module signing certificate not found uniquely')
    return found[0]


def recovery_files(vendor):
    records, _, platform, _, _ = REPACK['unpack'](vendor)
    files = {name[12:]: data for name, (_, data) in records.items() if name.startswith('lib/modules/')}
    listed = {}
    for row in records['e3-stage.sha256'][1].decode('ascii').splitlines():
        checksum, path = row.split('  ')
        name = Path(path).name
        require(path == '/lib/modules/' + name and name not in listed, 'invalid recovery manifest')
        listed[name] = checksum
    extra = files.pop('port17.sha256').decode('ascii').splitlines()
    require(len(extra) == 18 and all(listed.get(n) == h for h, n in (s.split() for s in extra)),
            'inconsistent TEST9 supplemental checksums')
    require(listed == {n: sha(v) for n, v in files.items()}, 'TEST9 ramdisk contents changed')
    require(sum(n.endswith('.ko') for n in files) == 208 and
            files['mtk-mmc.ko'].count(NOTE + bytes.fromhex(MMC_ID)) == 1,
            'unexpected TEST9 recovery modules')
    require([n for n, data in files.items() if data.endswith(SIGNATURE)] == ['zram.ko'],
            'unexpected signed TEST9 module inventory')
    return files, sha(platform)


def pair(boot, vendor_boot, bsp, dest, avbtool):
    require(not dest.exists() and not dest.is_symlink(), 'use a new output directory')
    boot_data = boot.read_bytes()
    vendor = vendor_boot.read_bytes()
    require(sha(boot_data) == BOOT_SHA and sha(vendor) == VENDOR_SHA, 'expected E3 boot and TEST9')
    # avbtool opens <partition_name>.img for each hash descriptor, which may
    # otherwise pick a different file next to a descriptively named input.
    with tempfile.TemporaryDirectory(dir=dest.parent) as tmp:
        for name, data in [('boot.img', boot_data), ('vendor_boot.img', vendor)]:
            path = Path(tmp) / name
            path.write_bytes(data)
            subprocess.run([avbtool, 'verify_image', '--image', path], check=True)
    require(boot_data[:8] == b'ANDROID!' and struct.unpack_from('<I', boot_data, 40)[0] == 4,
            'expected Android boot v4')
    length = struct.unpack_from('<I', boot_data, 8)[0]
    payload = boot_data[4096:4096 + length]
    image = gzip.decompress(payload)
    require(sha(image) == IMAGE_SHA and image.count(NOTE + bytes.fromhex(KERNEL_ID)) == 1,
            'TEST9 kernel identity mismatch')
    btf = image_btf(image)
    cert = certificate(image)
    config = gzip.decompress(image.split(b'IKCFG_ST', 1)[1].split(b'IKCFG_ED', 1)[0])
    versions = (bsp / 'vmlinux.symvers').read_bytes()
    require(sha(versions) == SYM_SHA, 'expected 18154844479 vmlinux.symvers')
    abi = check_symvers(image, versions.decode('ascii'))
    release = (bsp / 'kernel.release').read_bytes()
    require(b'Linux version ' + release.strip() + b' ' in image, 'release mismatch')
    require(config == (bsp / 'kernel.config').read_bytes() and
            image_btf(gzip.decompress((bsp / 'Image.gz').read_bytes())) == btf,
            'BSP configuration or BTF mismatch')
    files, platform = recovery_files(vendor)
    with tempfile.TemporaryDirectory(dir=dest.parent) as tmp:
        root = Path(tmp) / 'pair'
        bundle = root / 'bundle'
        modules = bundle / 'modules'
        modules.mkdir(parents=True)
        (root / 'Image').write_bytes(image)
        (root / 'vmlinux.btf').write_bytes(btf)
        for name, data in [('Image.gz', payload), ('module-cert.x509', cert),
                           ('kernel.config', config), ('kernel.release', release),
                           ('vmlinux.symvers', versions)]:
            (bundle / name).write_bytes(data)
        for name in ('modules.builtin', 'modules.builtin.modinfo'):
            require(files[name] == (bsp / name).read_bytes(), f'BSP differs from TEST9: {name}')
            (bundle / name).write_bytes(files[name])
        skipped = []
        for path in sorted((bsp / 'modules').glob('*.ko')):
            if path.name in REPLACED:
                continue
            data = path.read_bytes()
            if data.endswith(SIGNATURE):
                skipped.append(path.name)
                continue
            (modules / path.name).write_bytes(data)
        for name in REPLACED:
            (modules / name).write_bytes(files[name])
        verify_signatures([modules / 'zram.ko'], cert)
        metadata = {'boot': BOOT_SHA, 'vendor_boot': VENDOR_SHA, 'image': IMAGE_SHA,
                    'kernel_id': KERNEL_ID, 'mmc_id': MMC_ID, 'platform_fragment': platform,
                    'payload': sha(payload), 'config': sha(config), 'base_btf': sha(btf),
                    'certificate': sha(cert), 'symvers': sha(versions), 'abi': abi,
                    'recovery_modules': {n: sha(d) for n, d in files.items() if n.endswith('.ko')},
                    'recovery_load': files['modules.load'].decode('ascii').splitlines(),
                    'from_test9': sorted(REPLACED), 'excluded_signed_bsp': skipped,
                    'modules': {m.name: sha(m.read_bytes()) for m in sorted(modules.iterdir())}}
        (root / 'pair.json').write_text(json.dumps(metadata, indent=2) + '\n')
        root.rename(dest)
    print('TEST9:', KERNEL_ID, abi['counts'], 'signed zram verified')


def firmware(pair_dir, tfa):
    # Keep EL3 separate from Android; only the QEMU FIP receives a BL33 here.
    release = tfa / 'build/qemu/release'
    dest = pair_dir / 'tfa.bin'
    require(not dest.exists() and not dest.is_symlink(), 'use a new TF-A output')
    image = pair_dir / 'Image'
    require(sha(image.read_bytes()) == IMAGE_SHA, 'unexpected TEST9 BL33')
    with tempfile.TemporaryDirectory(dir=pair_dir) as tmp:
        fip = Path(tmp) / 'fip.bin'
        subprocess.run([tfa / 'tools/fiptool/fiptool', 'create', '--tb-fw', release / 'bl2.bin',
                        '--soc-fw', release / 'bl31.bin', '--nt-fw', image, fip], check=True)
        bios = Path(tmp) / 'tfa.bin'
        bios.write_bytes((release / 'bl1.bin').read_bytes().ljust(0x40000, b'\0') + fip.read_bytes())
        check_tfa(bios, image)
        bios.rename(dest)
    print('TF-A:', sha(dest.read_bytes()))


def extend(pair_dir, build_dir, dest):
    """Copy the matched input set and locally built modules into a new bundle."""
    meta = json.loads((pair_dir / 'pair.json').read_text())
    sources = json.loads((build_dir / 'build.json').read_text())
    require('drm' not in sources and not {'x6833b_drm_test.ko', 'x6833b_hrt_test.ko'}.intersection(sources['modules']),
            'DRM lab builds cannot be staged into the TEST9 pair')
    allowed = {n + '.ko' for n in (*BOARD, 'trans_sched', 'look_around')}
    require(not {'ports', 'vcu'}.intersection(sources) and sources['modules'].keys() <= allowed,
            'use only the base board build for the TEST9 pair')
    require(not dest.exists() and not dest.is_symlink(), 'use a new bundle directory')
    require(meta['image'] == sources['image'] == IMAGE_SHA and meta['base_btf'] == sources['base_btf']
            and meta['symvers'] == sources['kernel_symvers'] == SYM_SHA,
            'inconsistent module build and kernel')
    bundle = pair_dir / 'bundle'
    require(meta['modules'] == {p.name: sha(p.read_bytes()) for p in (bundle / 'modules').iterdir()},
            'changed module inputs')
    duplicate = meta['modules'].keys() & sources['modules'].keys()
    if duplicate:
        # The local copies of the tinysys providers exist for ABI comparison.
        # Keep the original BSP objects when reproducing the baseline.
        from ports import SPEAKER, TINYSYS, verify_providers
        require(duplicate == TINYSYS.keys() - {SPEAKER} and
                sources.get('tinysys') == verify_providers(bundle, build_dir), 'duplicate local provider')
    with tempfile.TemporaryDirectory(dir=dest.parent) as tmp:
        root = Path(tmp) / 'bundle'
        shutil.copytree(bundle, root)
        for name, expected in sources['modules'].items():
            require(re.fullmatch(r'[\w.+-]+\.ko', name), 'unexpected local module path')
            data = (build_dir / name).read_bytes()
            require(sha(data) == expected, f'local module changed: {name}')
            if name not in duplicate:
                (root / 'modules' / name).write_bytes(data)
        root.rename(dest)


def replace_vcu(bundle, build_dir, dest):
    """Stage the IOMMU-enabled VCU rebuild in a fresh copy of the full bundle."""
    require(not dest.exists() and not dest.is_symlink() and not dest.resolve().is_relative_to(bundle.resolve()),
            'use a separate new full bundle directory')
    meta = json.loads((build_dir / 'build.json').read_text())
    name = 'mtk-vcu.ko'
    old, new = bundle / 'modules' / name, build_dir / name
    require(meta.get('vcu') in ('base', 'target') and meta['image'] == IMAGE_SHA and
            sha(gzip.decompress((bundle / 'Image.gz').read_bytes())) == IMAGE_SHA and
            sha((bundle / 'vmlinux.symvers').read_bytes()) == meta['kernel_symvers'] == SYM_SHA and
            meta['reference'] == sha(old.read_bytes()) and
            meta['modules'] == {name: sha(new.read_bytes())} and meta['providers'] == {
                n: sha((bundle / 'modules' / (n + '.ko')).read_bytes()) for n in VCU_PROVIDERS},
            'wrong kernel, VCU variant or providers')
    before, after = (REPORT['read_module'](m) for m in (old, new))
    require(all(getattr(before, field) == getattr(after, field) for field in
                ('vermagic', 'depends', 'aliases', 'softdeps', 'firmware')) and
            not any(m.read_bytes().endswith(SIGNATURE) for m in (old, new)) and
            module_export_records(old) == module_export_records(new), 'VCU module contract changed')
    original = module_versions(old)[0]
    imports = module_versions(new)[0]
    require({'iommu_get_domain_for_dev', 'dma_set_mask', 'dma_set_coherent_mask'} <= imports.keys() and
            original.items() <= imports.items(), 'missing board VCU imports or changed symbol versions')
    with tempfile.TemporaryDirectory(dir=dest.parent) as tmp:
        root = Path(tmp) / 'bundle'
        shutil.copytree(bundle, root)
        shutil.copyfile(new, root / 'modules' / name)
        root.rename(dest)
    print(f'VCU board rebuild: {len(imports)} imports, original exports and providers preserved')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    modes = parser.add_subparsers(dest='mode', required=True)
    for task, names in [(pair, 'boot vendor_boot bsp dest avbtool'), (firmware, 'pair_dir tfa'),
                        (extend, 'pair_dir build_dir dest'), (replace_vcu, 'bundle build_dir dest')]:
        sub = modes.add_parser(task.__name__)
        for arg in names.split():
            sub.add_argument(arg, type=Path)
        sub.set_defaults(task=task)
    args = vars(parser.parse_args())
    args.pop('mode')
    args.pop('task')(**args)
