#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Make all stock modular providers addressable after Android SwitchRoot."""
import argparse
import json
from pathlib import Path
import shutil
import tempfile

from build import digest
from display_image import TEST22
from pair import HERE, recovery_files, require, sha
from stock_stage import ANDROID, BUILTIN, DLKM, GROUPS, REPORT, norm, stock_aliases

BASE = '5185be84e614919f46fd5165bfcb612fc92def29101456c94f7eefbe78b973f2'
STOCK = 'c7725bf50d369dcbd411668b1ad1a768e62bc645020145099a43bb43bc04cffc'


def inventory(stock, report):
    paths = sorted(stock.glob('*.ko'))
    require(len(paths) == 202 and {p.name for p in paths} == report['stock'].keys() and
            not any(p.is_symlink() for p in paths) and
            sha(''.join(f'{digest(p)}  {p.name}\n' for p in paths).encode()) == STOCK and
            (stock / 'modules.load').read_bytes() == (HERE.parent / 'stock/vendor_dlkm.load').read_bytes(),
            'expected all 202 original stock objects and the original load order')
    targets = {n: v['provider'] for n, v in report['stock'].items()}
    require({n for n, v in targets.items() if v == 'built-in'} == BUILTIN and
            len(set(targets.values())) == 201, 'unexpected built-in or duplicate provider')
    return targets


def build(stock, vendor_boot, stage, output):
    require(not output.exists() and not output.is_symlink(), 'use a fresh output')
    require(digest(stage / 'stages.json') == BASE and digest(vendor_boot) == TEST22,
            'use the TEST22 first stage with the TEST20 video builds')
    manifest = json.loads((stage / 'stages.json').read_text())
    targets = inventory(stock, manifest)
    files = DLKM['validate_source'](stage)
    early, _ = recovery_files(vendor_boot.read_bytes())
    previous = manifest['vendor_boot']
    resident = [n for n in previous if n in targets.values()]
    late = sum((manifest[g] for g in GROUPS[1:]), [])
    require(len(resident) == 38 and len(late) == 170 and not set(resident).intersection(late) and
            set(targets.values()) - {'built-in'} <= set(resident + late), 'unexpected deployment split')
    with tempfile.TemporaryDirectory(dir=output.parent) as tmp:
        root = Path(tmp) / 'stage'
        boot, dlkm = root / 'vendor_boot/lib/modules', root / DLKM['PREFIX']
        boot.mkdir(parents=True)
        dlkm.mkdir(parents=True)
        for name in previous:
            require(sha(early[name]) == manifest['sha256']['vendor_boot/lib/modules/' + name],
                    'early provider changed: ' + name)
            (boot / name).write_bytes(early[name])
        for name in files:
            shutil.copyfile(stage / DLKM['PREFIX'] / name, dlkm / name)
        # The original early modules remain necessary during recovery and before
        # /vendor_dlkm is mounted. Never schedule a second automatic insertion.
        for name in resident:
            shutil.copyfile(boot / name, dlkm / name)
        mods = {norm(n): REPORT['read_module'](boot / n) for n in previous}
        require(all(mods.values()) and len(mods) == 186, 'invalid early provider')
        indices, external, skipped = ANDROID['metadata'](
            mods, list(map(norm, resident)), [], '/vendor_dlkm/lib/modules',
            [norm(n) for n in previous if n not in resident])
        aliases = stock_aliases(targets, resident, set(mods) | set(map(norm, late)))
        require(not aliases.keys() & manifest['stock_aliases'].keys(), 'stock spelling collision')
        indices['modules.alias'].extend(f'alias {k} {v}' for k, v in aliases.items())
        for key, entries in indices.items():
            with (dlkm / key).open('a') as out:
                out.writelines(row + '\n' for row in entries)
        manifest['resident'] = resident
        manifest['stock_aliases'].update(aliases)
        manifest['early_dependencies'].update(external)
        manifest['unrepresentable_aliases'].extend(skipped)
        for path in sorted(dlkm.iterdir()):
            path.chmod(0o644)
            manifest['sha256'][DLKM['PREFIX'] + path.name] = digest(path)
        (root / 'stages.json').write_text(json.dumps(manifest, indent=2) + '\n')
        result = DLKM['validate_source'](root)
        require(len(result) == 212 and all(result[n] == files[n] for n in late + ['modules.load']),
                'unexpected change to existing modules or automatic order')
        root.rename(output)
    print('200 stock providers, 8 helpers, 2 built-in; 38 resident; aliases:', len(manifest['stock_aliases']))
    print('stages.json:', digest(output / 'stages.json'))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for key in 'stock vendor_boot stage output'.split():
        parser.add_argument(key, type=Path)
    build(**vars(parser.parse_args()))
