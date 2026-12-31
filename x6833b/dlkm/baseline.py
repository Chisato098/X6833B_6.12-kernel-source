#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Recover the TEST2 staging inputs from the two published raw images."""
import argparse
import json
from pathlib import Path
import subprocess
import tempfile

from build import digest
from package import IMAGE, VCU
from pair import SYM_SHA, VENDOR_SHA, recovery_files, require, sha
from test9_stage import ANDROID, DLKM, REPORT, check_versions, read_symvers, verify_signatures

# The original reports include the earlier independent boot plan and the
# unused BSP inventory. The compact pair retains every consumed field and
# every file digest, including those for the four Android text indexes.
ORIGINAL = ('2044da13bcf9bafff3836d3ad7dcfcbc6b90ed9e0d9564ea4351fa526a099e8b',
            'f2f2aa4916f59559ca6fdbcfcae310eb4db3a1596620e4bb5dbd8c8bf5fb6b2d')
IMPORTED = ('5db50d7b55a251882efdbedd72ed46cd7fec3a552eef495dbca8940e979028c1',
            '8e8d3f315d6eae6d801474e3b43a8e06fdb2b3850bfa6ea6793871e11e2b11fe')
REPORTS = ('stages.json', 'candidates.json')
MISSING = {'fpsgo.ko', 'pnpmgr.ko', 'tran_fre.ko', 'dev_gc.ko', 'defrag_gc_ko.ko'}


def checked(folder):
    data = [(folder / name).read_bytes() for name in REPORTS]
    require(tuple(map(sha, data)) in (ORIGINAL, IMPORTED), 'expected the original or imported TEST2 reports')
    return tuple(map(json.loads, data))


def mapping(builtin):
    result = {}
    verify = ANDROID['VERIFY']
    for key, names in verify['stock_lists']().items():
        if not key.startswith('vendor_dlkm.'):
            continue
        rows = result[key] = {}
        for n in names:
            stem = n.removesuffix('.ko')
            target = 'mtk_gpueb' if stem == 'gpueb' else verify['REPLACEMENTS'].get(stem, stem)
            rows[n] = 'unresolved' if n in MISSING else 'built-in' if n in builtin else target + '.ko'
    return result


def recover(test9, test2, bundle, tools, output):
    require(not output.exists() and not output.is_symlink(), 'use a new staging directory')
    vendor = test9.read_bytes()
    require(sha(vendor) == VENDOR_SHA and digest(test2) == IMAGE and
            digest(bundle / 'vmlinux.symvers') == SYM_SHA, 'wrong TEST9, TEST2 or kernel')
    files, platform = recovery_files(vendor)
    rows = mapping({Path(n).name for n in files['modules.builtin'].decode().splitlines()})
    with tempfile.TemporaryDirectory(dir=output.parent) as tmp:
        root = Path(tmp) / 'stage'
        early = root / 'vendor_boot/lib/modules'
        late = root / DLKM['PREFIX']
        early.mkdir(parents=True)
        subprocess.run([tools / 'fsck.erofs', '--extract=' + str(root / 'vendor_dlkm'), test2], check=True)
        first = files['modules.load'].decode().splitlines()
        auto = (late / 'modules.load').read_text().splitlines()
        rc = [n for n in rows['vendor_dlkm.insmod'].values() if n != 'unresolved']
        optional = list(rows['vendor_dlkm.optional'].values())
        require([len(group) for group in (first, auto, rc, optional)] == [186, 136, 8, 14] and
                files['modules.load'] == files['modules.load.recovery'] and digest(late / 'mtk-vcu.ko') == VCU,
                'unexpected TEST2 inventory')
        for n in first:
            (early / n).write_bytes(files[n])
        selected = [REPORT['read_module'](d / n) for d, group in ((early, first), (late, auto + rc + optional))
                    for n in group]
        count, errors = check_versions(selected, read_symvers(bundle / 'vmlinux.symvers'))
        require(count == 19533 and not errors, 'mismatched TEST2 symbol versions')
        verify_signatures([early / 'zram.ko'], (bundle / 'module-cert.x509').read_bytes())
        release = (bundle / 'kernel.release').read_text().strip()
        hashes = {str(p.relative_to(root)): digest(p) for d in (early, late) for p in sorted(d.iterdir())}
        manifest = dict(vendor_boot=first, vendor_dlkm=auto, insmod=rc, optional=optional, release=release,
                        vendor_boot_sha256=VENDOR_SHA, platform=platform, symbol_versions=count, sha256=hashes)
        for name, data in zip(REPORTS, (manifest, {'release': release, 'stock': rows})):
            (root / name).write_text(json.dumps(data, indent=2) + '\n')
        checked(root)
        require(len(DLKM['validate_source'](root)) == 162, 'wrong TEST2 file count')
        root.rename(output)
    print('TEST9 + TEST2: 186 early, 158 late, four indexes and 19,533 symbol versions verified')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in 'test9 test2 bundle tools output'.split():
        parser.add_argument(arg, type=Path)
    recover(**vars(parser.parse_args()))
