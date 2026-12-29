#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Stage a matching 6.12 recovery module set, not a flashable boot image."""

import argparse
from collections import Counter
import hashlib
import json
from pathlib import Path
import runpy
import shutil
import tempfile

from module_abi import SIGNATURE, check_versions, read_symvers, verify_signatures


ANDROID = runpy.run_path(str(Path(__file__).with_name('stage-android.py')))
VERIFY = ANDROID['VERIFY']
REPORT = VERIFY['REPORT']
normalize = REPORT['module_name']
REFERENCE = ('https://github.com/opek098/ofox_tree_X6833B/tree/'
             '290e6b3ebd80403e755e495288735e0bd30b6d40')


def inventory_names():
    automatic = REPORT['read_list']('vendor_boot.load.recovery')
    extra = REPORT['read_list']('vendor_boot.recovery.extra')
    if (len(automatic) != 199 or len(extra) != 10 or set(automatic) & set(extra) or
            len(set(automatic + extra)) != 209):
        raise ValueError('expected the pinned 209-file/199-load-entry recovery inventory')
    return automatic, extra


def plan(mods, rows, automatic, extra):
    """Keep implicit board providers; do not turn optional stock files into autoloads."""
    def roots(names):
        return [normalize(rows[n]) for n in names if rows[n].endswith('.ko') and
                normalize(rows[n]) not in ANDROID['HOLD']]

    auto = ANDROID['ordered'](mods, list(map(normalize, ANDROID['EARLY'])) + roots(automatic))
    optional = ANDROID['ordered'](mods, roots(extra), auto)
    if ANDROID['HOLD'].intersection(auto + optional):
        raise ValueError('held recovery module pulled in through a dependency')
    if not set(map(normalize, REPORT['STORAGE_ROOTS'])) <= set(auto):
        raise ValueError('missing first-stage recovery storage provider')
    return auto, optional


def stage(bundle, out, strip, extra_modules=()):
    inventory = REPORT['inventory']([bundle / 'modules', *extra_modules])
    # Also checks the real kernel image, config, providers and module signatures.
    baseline = VERIFY['validate'](bundle, inventory)
    magic = next(iter(inventory.values()))[0].vermagic
    auto_names, extra_names = inventory_names()
    builtin = {Path(n).name for n in (bundle / 'modules.builtin').read_text().splitlines()}
    rows, roots = VERIFY['select'](auto_names + extra_names, inventory, magic, builtin)
    all_order, errors = REPORT['dependency_order'](
        list(map(normalize, ANDROID['EARLY'])) + roots, inventory, magic, 'recovery analysis')
    if errors:
        raise ValueError('\n'.join(errors))
    mods = {key: REPORT['choose_module'](key, inventory, magic) for key in all_order}
    automatic, optional = plan(mods, rows, auto_names, extra_names)
    keys = automatic + optional
    selected = [mods[key] for key in keys]
    REPORT['check_board_bindings'](selected)
    count, errors = check_versions(selected, read_symvers(bundle / 'vmlinux.symvers'))
    if errors:
        raise ValueError('\n'.join(errors[:30]))
    directory, external, aliases = ANDROID['emit'](
        out, mods, keys, automatic, '/lib/modules', strip)
    assert not external
    shutil.copyfile(directory / 'modules.load', directory / 'modules.load.recovery')
    for name in ('modules.builtin', 'modules.builtin.modinfo'):
        shutil.copyfile(bundle / name, directory / name)
    deployed = REPORT['inventory']([directory])
    deployed_modules = [REPORT['choose_module'](key, deployed, magic) for key in keys]
    after, errors = check_versions(deployed_modules, read_symvers(bundle / 'vmlinux.symvers'))
    if errors or after != count:
        raise ValueError('stripped recovery module ABI differs: ' + '\n'.join(errors[:30]))
    for before, current in zip(selected, deployed_modules):
        if (before.depends, before.aliases, before.firmware, before.softdeps) != (
                current.depends, current.aliases, current.firmware, current.softdeps):
            raise ValueError('module metadata changed: ' + before.path.name)
    verify_signatures([m.path for m in deployed_modules if m.path.read_bytes().endswith(SIGNATURE)],
                      (bundle / 'module-cert.x509').read_bytes())
    kernel = out / 'kernel'
    kernel.mkdir()
    for name in ('Image.gz', 'kernel.release', 'kernel.config', 'module-cert.x509', 'vmlinux.symvers'):
        shutil.copyfile(bundle / name, kernel / name)
    details = {}
    for name, target in rows.items():
        status = target if target in ('built-in', 'unresolved') else (
            'held' if normalize(target) in ANDROID['HOLD'] else (
                'automatic' if normalize(target) in automatic else 'optional'))
        details[name] = {'candidate': target, 'status': status,
                         'in_stock_recovery_load': name in auto_names}
    result = {'purpose': 'Offline matching recovery module/kernel staging only. Do not flash.',
              'reference': REFERENCE, 'release': baseline['release'],
              'stock_files': 209, 'stock_load_entries': 199,
              'stock_status_counts': dict(sorted(Counter(r['status'] for r in details.values()).items())),
              'module_files': len(keys), 'symbol_versions': count,
              'automatic': [mods[key].path.name for key in automatic],
              'optional': [mods[key].path.name for key in optional],
              'stock': details, 'unrepresentable_aliases': aliases,
              'candidate_inputs_sha256': {
                  m.path.name: hashlib.sha256(m.path.read_bytes()).hexdigest()
                  for m in mods.values()},
              'declared_firmware': {m.path.name: m.firmware for m in selected if m.firmware},
              'sha256': {str(p.relative_to(out)): hashlib.sha256(p.read_bytes()).hexdigest()
                         for folder in (directory, kernel) for p in sorted(folder.iterdir())}}
    (out / 'recovery.json').write_text(json.dumps(result, indent=2) + '\n')
    print(f'Recovery: {len(keys)} module files, {len(automatic)} automatic, '
          f'{len(optional)} optional, {count} matching CRCs')
    print('209 stock entries:', result['stock_status_counts'])
    print('No phone boot image, firmware or AVB chain. Original E1/E2 must stay unchanged.')
    return result


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('bundle', type=Path)
    parser.add_argument('output', type=Path)
    parser.add_argument('--extra-modules', type=Path, action='append', default=[])
    parser.add_argument('--strip', default='llvm-strip')
    args = parser.parse_args()
    if args.output.exists() or args.output.is_symlink():
        parser.error('output must be a new directory')
    with tempfile.TemporaryDirectory(dir=args.output.parent) as temp:
        root = Path(temp) / 'recovery'
        stage(args.bundle, root, args.strip, args.extra_modules)
        root.rename(args.output)
