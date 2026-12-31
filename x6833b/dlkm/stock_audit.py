#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Compare stock export names and consumer edges with verified live inventories."""
import argparse
from collections import Counter, defaultdict
import json
from pathlib import Path
import tempfile

from elftools.elf.elffile import ELFFile

from build import digest, module_versions, read_symvers
from display_image import TEST22, TEST23, TEST24, TEST25
from pair import SYM_SHA, require, sha
from resident import inventory
from stock_guest import FULL, PERIPHERALS, VIDEO_STAGES, check_stages, identities, split_count
from stock_stage import DLKM, GROUPS


def info(path, legacy=False):
    with path.open('rb') as f:
        elf = ELFFile(f)
        require(elf['e_type'] == 'ET_REL' and elf['e_machine'] == 'EM_AARCH64', 'wrong ELF: ' + path.name)
        fields = defaultdict(list)
        for line in elf.get_section_by_name('.modinfo').data().decode().split('\0'):
            key, _, value = line.partition('=')
            if key in ('alias', 'firmware', 'depends', 'name'):
                fields[key].append(value)
        if legacy:
            imports, exports = set(), set()
            for s in elf.get_section_by_name('.symtab').iter_symbols():
                if s['st_shndx'] == 'SHN_UNDEF' and s['st_info']['bind'] == 'STB_GLOBAL':
                    imports.add(s.name)
                if s.name.startswith('__ksymtab_') and s.name != '__ksymtab_strings':
                    exports.add(s.name[len('__ksymtab_'):])
            return imports, exports, fields
    imports, exports = module_versions(path)
    return imports, exports, fields


def audit(stock, stage, symvers, toolbox, ramdisk, output):
    require(not output.exists() and not output.is_symlink(), 'use a new output folder')
    manifest = json.loads((stage / 'stages.json').read_text())
    first = manifest['vendor_boot_sha256']
    scripts = {
        TEST22: ('c523ded77ab9ba382a4eb8ebbac27c2aeecb65b08d38f1bc003481d1d951a372',
                 '4fc6f47e8be3f9426fc4525c6e9253d7e88a5e38abfd8f52e0eb365492e3ff16'),
        TEST23: ('68cf94f0d510a3ba29b6544c938b0eb23e3c1332e61470a3041c30d6a2967166',
                 '64e76358346d832abd7e66e27dee54df4a77b15b731c857691e1b31f8d86807e'),
        TEST25: ('78e6c1ce0b9a40ba9171686eb6b28fd8bcf9525dcd630632556d3aeeb8d64893',
                 '87269f9fc7d3fb8ddf6e3c21bf862c0a297eb3000385d444a356fcaeab2aa530'),
    }
    scripts[TEST24] = scripts[TEST23]
    late = PERIPHERALS if first == TEST25 else FULL
    require(first in scripts and digest(symvers) == SYM_SHA and
            digest(stage / 'stages.json') == VIDEO_STAGES[first, late],
            'expected a pinned stage and matching kernel exports')
    names = inventory(stock, manifest)
    files = DLKM['validate_source'](stage)
    pins = {'vendor_boot_a.img': first, 'test.img': late,
            'identities': sha(identities(stage, manifest).encode()),
            'sums': sha(''.join(f'{h}  {n}\n' for n, h in sorted(files.items())).encode())}
    live = f'LIVE-IDENTITIES:{356 + split_count(manifest)}'
    for log, script in zip((toolbox, ramdisk), scripts[first]):
        trial = json.loads(log.with_suffix('.inputs.json').read_text())
        require(trial['script'] == script, 'wrong Android resolver script')
        text = log.read_text(errors='replace')
        require(all(trial['inputs'][key] == value for key, value in pins.items()) and
                all(text.count(k + '\n') == 1 for k in ('STOCK:200', live, 'X6833B-LAB-OK')),
                'unmatched Android resolver run')
        check_stages(text, manifest)
    owners, versions = {}, read_symvers(symvers)
    owners.update(dict.fromkeys(versions, 'vmlinux'))
    deployed = {}
    for group in GROUPS:
        for n in manifest[group]:
            key = ('vendor_boot' if group == 'vendor_boot' else 'vendor_dlkm') + '/lib/modules/' + n
            path = stage / key
            require(digest(path) == manifest['sha256'][key] and n not in deployed, 'wrong object: ' + n)
            imports, exports, fields = deployed[n] = info(path)
            for symbol, crc in imports.items():
                require(versions.get(symbol) == crc, f'{n}: missing or mismatched symbol {symbol}')
            for symbol, crc in exports.items():
                require(symbol not in owners, f'{n}: duplicate export {symbol}')
                owners[symbol], versions[symbol] = n, crc
    old = {n: info(stock / n, True) for n in names}
    consumers = defaultdict(list)
    for name, (imports, _, _) in old.items():
        for symbol in imports:
            consumers[symbol].append(name)
    totals = Counter()
    report = {}
    lines = ['stock\tprovider\tstage\tstock_exports\tsame_name_here\tmoved\tabsent\told_importers_of_absent\told_aliases_not_here\tdeclared_firmware']
    for n, provider in names.items():
        _, symbols, meta = old[n]
        _, _, new = deployed.get(provider, ({}, {}, defaultdict(list)))
        missing, moved, same = {}, {}, []
        for symbol in sorted(symbols):
            if symbol not in owners:
                missing[symbol] = sorted(consumers[symbol])
                for other in missing[symbol]:
                    target = names[other]
                    require(target not in deployed or symbol not in deployed[target][0],
                            'unresolved live import: ' + symbol)
            elif owners[symbol] == provider or (provider == 'built-in' and owners[symbol] == 'vmlinux'):
                same.append(symbol)
            else:
                moved[symbol] = owners[symbol]
        used = sorted({s for group in missing.values() for s in group})
        aliases = sorted(set(meta['alias']) - set(new['alias']))
        row = dict(manifest['stock'][n], old=meta, new=new, missing_with_old_consumers=missing,
                   moved=moved, same_export_names=same, old_aliases_not_here=aliases)
        report[n] = row
        totals.update(stock_exports=len(symbols), same=len(same), moved=len(moved), missing=len(missing),
                      missing_with_old_consumers=sum(map(bool, missing.values())), modules_with_gaps=bool(missing))
        lines.append('\t'.join(map(str, (n, provider, row['stage'], len(symbols), len(same), len(moved),
                                         len(missing), ','.join(used), len(aliases), ','.join(new['firmware'])))))
    totals.update(live_imports=sum(len(row[0]) for row in deployed.values()), deployed=len(deployed))
    require(totals['live_imports'] == manifest['symbol_versions'] and len(deployed) == 356,
            'unexpected version inventory')
    with tempfile.TemporaryDirectory(dir=output.parent) as tmp:
        folder = Path(tmp) / 'audit'
        folder.mkdir()
        (folder / 'modules.tsv').write_text('\n'.join(lines) + '\n')
        (folder / 'audit.json').write_text(json.dumps(dict(totals=totals, modules=report), indent=2) + '\n')
        folder.rename(output)
    print(dict(totals))
    print('Export names and declared aliases only. Review driver behavior and hardware separately.')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for key in 'stock stage symvers toolbox ramdisk output'.split():
        parser.add_argument(key, type=Path)
    audit(**vars(parser.parse_args()))
