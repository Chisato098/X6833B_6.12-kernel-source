#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Retain the pinned TEST9 module order. Build only the second-stage delta."""
import argparse
import json
from pathlib import Path
import runpy
import shutil
import sys
import tempfile

from pair import VENDOR_SHA, recovery_files, require, sha

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
from module_abi import SIGNATURE, check_versions, read_symvers, verify_signatures

ANDROID = runpy.run_path(str(HERE.parent / 'stage-android.py'))
DLKM = runpy.run_path(str(HERE.parent / 'make-dlkm.py'))
REPORT = ANDROID['REPORT']
norm = ANDROID['normalize']


def delta(baseline, previous):
    # Never add anything to TEST9, even when that module is held in the
    # independent 118-module development plan. In particular RT9471 remains
    # owned by the existing limited-current TEST9 implementation.
    seen = set(map(norm, previous))
    require(len(seen) == len(previous) and set(map(norm, baseline['vendor_boot'])) <= seen,
            'missing or duplicate TEST9 first-stage provider')
    result = {'vendor_boot': list(previous)}
    retired = []
    for group in ('vendor_dlkm', 'insmod', 'optional'):
        result[group] = []
        for name in baseline[group]:
            key = norm(name)
            if key in seen:
                require(group == 'vendor_dlkm' and name in previous and name not in retired,
                        f'duplicate late request: {name}')
                retired.append(name)
                continue
            require(key not in ANDROID['HOLD'], f'held module in TEST9 vendor_dlkm: {name}')
            seen.add(key)
            result[group].append(name)
    result['already_in_test9'] = retired
    result['held'] = [n for n in baseline['held'] if n not in previous]
    result['existing_test9_only'] = [n for n in previous if n not in baseline['vendor_boot'] + retired]
    return result


def build(vendor_boot, bundle, baseline, output):
    require(not output.exists() and not output.is_symlink(), 'use a new output directory')
    vendor = vendor_boot.read_bytes()
    require(sha(vendor) == VENDOR_SHA, 'expected unmodified TEST9')
    files, platform = recovery_files(vendor)
    previous = files['modules.load'].decode('ascii').splitlines()
    require(len(previous) == 186 and files['modules.load'] == files['modules.load.recovery'],
            'unexpected TEST9 load list')
    reference = json.loads((baseline / 'stages.json').read_text())
    DLKM['validate_source'](baseline)
    result = delta(reference, previous)
    require(len(result['already_in_test9']) == 64 and set(result['existing_test9_only']) ==
            {'rt9471.ko', 'aw862xx_haptic.ko', 'tran_expand_key.ko', 'mtk_gpueb.ko'},
            'review changes to the independent normal boot plan')
    for name in reference['vendor_boot']:
        require(sha(files[name]) == reference['sha256']['vendor_boot/lib/modules/' + name],
                'TEST9 and early provider disagree: ' + name)
    for name in result['already_in_test9']:
        require(sha(files[name]) == reference['sha256']['vendor_dlkm/lib/modules/' + name],
                'TEST9 and late provider disagree: ' + name)
    with tempfile.TemporaryDirectory(dir=output.parent) as tmp:
        root = Path(tmp) / 'stage'
        early = root / 'vendor_boot/lib/modules'
        late = root / 'vendor_dlkm/lib/modules'
        early.mkdir(parents=True)
        late.mkdir(parents=True)
        # These early copies are for the offline guest only. They never enter
        # vendor_dlkm. No image containing a repacked TEST9 is generated.
        for name in previous:
            (early / name).write_bytes(files[name])
        names = result['vendor_dlkm'] + result['insmod'] + result['optional']
        for name in names:
            shutil.copyfile(baseline / 'vendor_dlkm/lib/modules' / name, late / name)
            (late / name).chmod(0o644)
        order = previous + names
        selected = [REPORT['read_module']((early if n in previous else late) / n) for n in order]
        require(all(selected) and len({m.vermagic for m in selected}) == 1, 'mixed module release')
        mods = dict(zip(map(norm, order), selected))
        require(len(mods) == len(order), 'duplicate normalized module names')
        versions = read_symvers(bundle / 'vmlinux.symvers')
        count, errors = check_versions(selected, versions)
        require(not errors, str(errors[:15]))
        signed = [m.path for m in selected if m.path.read_bytes().endswith(SIGNATURE)]
        require(signed == [early / 'zram.ko'], 'unexpected signed module set')
        verify_signatures(signed, (bundle / 'module-cert.x509').read_bytes())
        REPORT['check_board_bindings'](selected)
        auto = list(map(norm, result['vendor_dlkm']))
        earlier = list(map(norm, previous))
        ANDROID['validate_rc'](mods, list(map(norm, result['insmod'])), earlier + auto)
        metadata, external, omitted = ANDROID['metadata'](
            mods, list(map(norm, names)), auto, '/vendor_dlkm/lib/modules', earlier)
        for n, lines in metadata.items():
            (late / n).write_text(''.join(line + '\n' for line in lines))
            (late / n).chmod(0o644)
        result.update(purpose='Offline and read-only filesystem tests with the original TEST9 first stage.',
                      release=reference['release'], vendor_boot_sha256=VENDOR_SHA, platform=platform,
                      symbol_versions=count, early_dependencies=external,
                      unrepresentable_aliases=omitted,
                      declared_firmware={m.path.name: m.firmware for m in selected if m.firmware},
                      sha256={str(p.relative_to(root)): sha(p.read_bytes())
                              for folder in (early, late) for p in sorted(folder.iterdir())})
        (root / 'stages.json').write_text(json.dumps(result, indent=2) + '\n')
        shutil.copyfile(baseline / 'candidates.json', root / 'candidates.json')
        DLKM['validate_source'](root)
        print('TEST9 early', len(previous), 'automatic', len(auto), 'insmod', len(result['insmod']),
              'optional', len(result['optional']), 'retired', len(result['already_in_test9']),
              'checked symbols', count)
        root.rename(output)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ('vendor_boot', 'bundle', 'baseline', 'output'):
        parser.add_argument(key, type=Path)
    build(**vars(parser.parse_args()))
