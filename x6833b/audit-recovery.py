#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Compare the supplied stock recovery ELF interfaces with matching 6.12 candidates.

This reports interfaces, not binary compatibility or hardware equivalence. Never
copy a stock module into a 6.12 stage, and never compare CRCs across kernel ABIs.
"""

import argparse
from collections import Counter
from functools import cache
import hashlib
import json
from pathlib import Path
import runpy

from elftools.elf.elffile import ELFFile
from module_abi import check_versions, module_versions, read_symvers


RECOVERY = runpy.run_path(str(Path(__file__).with_name('stage-recovery.py')))
REPORT = RECOVERY['REPORT']
normalize = RECOVERY['normalize']
HOLD_NOTES = {
    'tkv_recovery': 'Recovery/debug variant; keep the normal TKV provider.',
    'isee': 'Alternative TEE; this board uses its existing Trustonic OEM stack.',
    'iommu_test': 'IOMMU self-test is not a recovery service.',
    'mtk_scpsys_bringup': 'Bring-up power-domain provider; conflicts with normal provider.',
    'clk_bringup': 'Bring-up clocks; not the normal MT6789 clock providers.',
    'mtk_spmi_pmic': 'No SPMI host in the inspected recovery DT.',
    'spmi_mtk_pmif': 'No SPMI host in the inspected recovery DT; bus lifecycle untested.',
    'rt9471': 'Stock uses richtek,swchg; binding/charger-class integration unverified.',
    'sc8548_charger': 'Stock primary/secondary roles and IRQ bindings unverified.',
    'mtk_pep40': 'Fast-charge policy and physical charger providers unverified.',
    'mtk_pep20': 'Fast-charge policy and physical charger providers unverified.',
    'mtk_pep': 'Fast-charge policy and physical charger providers unverified.',
    'mtk_pd_charging': 'PD policy and physical charger providers unverified.',
    'mtk_pep50': 'Fast-charge policy and physical charger providers unverified.',
    'mtk_scp_audio': 'SCP firmware, shared-memory and callback teardown unverified.',
    'shrink_slabd': 'Background reclaim implementation still needs runtime validation.',
    'mtk_chg_det': 'RAM IIO/provider tests only; physical PMIC/BC1.2/charging unverified.',
    'aw862xx_haptic': 'GPL source port is held: stock FF/streaming ABI, motor calibration, firmware and physical haptics unvalidated.',
    'usb_meta': 'Factory USB mode; keep normal recovery ADB/configfs ownership.',
    'meta': 'Factory USB mode; explicit bootmode/UDC ownership is required, not normal recovery autoload.',
    'fs3xxx_haptic': 'Initial FourSemi API build only; stock streaming/firmware and device lifecycle unvalidated.',
    'tran_fastcharge_voltage': 'Voltage transaction component only; stock fast-charge policy, USB owner and physical protections remain unvalidated.',
    'mtk_gpueb': 'New-generation GPUEB: physical reservation ownership, IPI/logger init/unwind and stock firmware protocol remain unvalidated.',
    'gpueb': 'Stock-name GPUEB candidate is unresolved; do not stage it merely by filename.',
    'fair': 'Stock scheduler hook semantics and coexistence with the MT6789 VIP provider require device tests.',
    'vcp': 'VCP firmware, memory reservations and wake-up handshakes need MT6789 validation.',
    'look_around': 'Reclaim tested with synthetic workloads only; physical memory pressure and policy unverified.',
    'trans_sched': 'Scheduler accounting and ioctl tests do not validate the stock Android scheduling policy.',
    'fpsgo': 'The OEM XGF callbacks are separate from the MediaTek FPSGO core.',
    'pnpmgr': 'Private FPSGO GCC controls and thermal policy are unavailable on this BSP.',
    'tran_fre': 'Frame forecasting and frequency-ceiling integration need the missing OEM FPSGO hooks.',
    'dev_gc': 'Stock UFS maintenance commands target a different device revision; no validated 6.12 path.',
    'defrag_gc_ko': 'Legacy F2FS defragmentation uses private 4.19 interfaces; storage safety unverified.',
}
UNRESOLVED_NOTES = {
    'aw862xx_haptic.ko': 'GPL haptic_nv development port exists separately; no validated stock FF/streaming/chip/firmware replacement.',
    'fair.ko': 'Vendor scheduler hooks/data interfaces have no validated 6.12 implementation.',
    'fs3xxx_haptic.ko': '88 matching imports; bounded RAM loader passes 1,576 assertions x3. Stock streaming/real firmware and full probe/FF/LED lifecycle remain unvalidated.',
    'gpueb.ko': 'Actual OF memory parser/getters pass 5,083 RAM/fault checks x3; reservation ownership, complete probe/IPI/logger/firmware remain unvalidated.',
    'meta.ko': 'usb_meta lifecycle/stock alias/log ABI pass 1,668 dummy-USB assertions; bootstrap, physical factory USB/ADB ownership and host I/O remain unreviewed.',
    'mtk-mmc-autok.ko': '6.12 mtk-mmc includes tuning internally; legacy 18-export AutoK API is not reproduced or claimed equivalent.',
    'mtk_tran_hvdcp20.ko': 'Shared stock-sequence voltage component has RAM supplier/fault/lifetime tests; full algorithm/PCB/bypass/USB owner/physical charging remain unported.',
    'mtk_tran_tc30.ko': 'Shared stock-sequence voltage component has RAM supplier/fault/lifetime tests; full algorithm/PCB/bypass/USB owner/physical charging remain unported.',
    'pca_rfc_ta.ko': 'RS4 RFC driver is not a validated replacement for the X6833B multi-module charger policy.',
    'rfc_ta.ko': 'RS4 RFC driver is not a validated replacement for the X6833B multi-module charger policy.',
    'spmi-mtk-pmif.ko': '335 matching closure imports; private controller state/request checks pass 4,453 RAM-MMIO assertions x3. DT/debug/routing/IRQ teardown unvalidated; no inspected SPMI host.',
    'tran_auto_test.ko': 'Factory power-supply/sysfs interfaces and charger-policy integration still need a port.',
    'tran_battery_aging.ko': 'Depends on the unresolved tran_chg aging/coulomb interfaces.',
    'tran_chg.ko': 'Transsion JEITA/thermal/current policy has no validated 6.12 replacement.',
    'tran_expand_key.ko': 'Long-press timers/reboot/hang hooks need a real lifecycle-safe 6.12 port, not empty exports.',
    'tran_fp.ko': 'SPI/panel/Trustonic transport and device-specific fingerprint protocol remain unported.',
    'tran_otg.ko': 'OTG thermal/voltage protection and charger/adapter callbacks remain unported.',
    'usb_switch.ko': 'USB D+/D- switching and RFC policy depend on unresolved factory/charger modules.',
}


def stock_interface(path):
    """Read only ELF metadata; do not execute or patch the supplied 5.10 module."""
    with path.open('rb') as stream:
        elf = ELFFile(stream)
        if (elf.elfclass != 64 or not elf.little_endian or elf['e_type'] != 'ET_REL' or
                elf['e_machine'] != 'EM_AARCH64'):
            raise ValueError(f'{path.name}: expected an arm64 relocatable ELF')
        info, symbols = elf.get_section_by_name('.modinfo'), elf.get_section_by_name('.symtab')
        if info is None or symbols is None:
            raise ValueError(f'{path.name}: missing module metadata/symbols')
        metadata = {}
        for field in info.data().split(b'\0'):
            key, sep, value = field.partition(b'=')
            if sep:
                metadata.setdefault(key.decode('ascii'), []).append(value.decode('utf8', 'replace'))
        exports, imports = set(), set()
        for symbol in symbols.iter_symbols():
            if symbol.name.startswith('__ksymtab_'):
                exports.add(symbol.name.removeprefix('__ksymtab_'))
            if symbol['st_shndx'] == 'SHN_UNDEF' and symbol.name:
                imports.add(symbol.name)
    return {'sha256': hashlib.sha256(path.read_bytes()).hexdigest(),
            'vermagic': metadata.get('vermagic', []),
            'depends': [n for row in metadata.get('depends', []) for n in row.split(',') if n],
            'aliases': metadata.get('alias', []), 'firmware': metadata.get('firmware', []),
            'exports': sorted(exports), 'imports': sorted(imports)}


def interface_difference(stock, imports, exports, aliases):
    return {'stock_exports_not_in_candidate': sorted(set(stock['exports']) - set(exports)),
            'candidate_additional_exports': sorted(set(exports) - set(stock['exports'])),
            'stock_aliases_not_in_candidate': sorted(set(stock['aliases']) - set(aliases)),
            'candidate_import_count': len(imports)}


def audit(stock, bundle, stage, extra_modules=()):
    automatic, extra = RECOVERY['inventory_names']()
    expected = set(automatic + extra)
    if {p.name for p in stock.glob('*.ko')} != expected:
        raise ValueError('stock directory differs from the pinned 209-file recovery inventory')
    if (stage['reference'] != RECOVERY['REFERENCE'] or stage['stock_files'] != 209 or
            set(stage['stock']) != expected):
        raise ValueError('stage report differs from the pinned recovery inventory')
    inventory = REPORT['inventory']([bundle / 'modules', *extra_modules])
    release = (bundle / 'kernel.release').read_text().strip()
    versions = read_symvers(bundle / 'vmlinux.symvers')
    read_versions = cache(module_versions)
    rows = {}
    for name in sorted(expected):
        row = dict(stage['stock'][name])
        original = stock_interface(stock / name)
        row['stock_interface'] = original
        target = row['candidate']
        if target.endswith('.ko'):
            key = normalize(target)
            matching = [m for m in inventory.get(key, ()) if m.release == release]
            if not matching:
                raise ValueError(f'{name}: missing staged candidate {target}')
            magic, = {m.vermagic for m in matching}
            selected = REPORT['choose_module'](key, inventory, magic)
            digest = hashlib.sha256(selected.path.read_bytes()).hexdigest()
            if stage['candidate_inputs_sha256'].get(target) != digest:
                raise ValueError(f'{target}: candidate changed since recovery staging')
            order, errors = REPORT['dependency_order']([key], inventory, magic, name)
            if errors:
                raise ValueError('\n'.join(errors))
            closure = [REPORT['choose_module'](k, inventory, magic) for k in order]
            count, errors = check_versions(closure, versions, read_versions)
            if errors:
                raise ValueError('\n'.join(errors[:20]))
            imports, exports = read_versions(selected.path)
            row.update(interface_difference(original, imports, exports, selected.aliases))
            row.update({'candidate_sha256': digest,
                        'candidate_depends': list(selected.depends),
                        'candidate_aliases': list(selected.aliases),
                        'candidate_exports': sorted(exports),
                        'dependency_order': [m.path.name for m in closure],
                        'closure_symbol_versions': count,
                        'kind': 'same-name' if target == name else 'replacement'})
            if row['status'] == 'held':
                row['note'] = HOLD_NOTES.get(key, 'Held by the recovery staging policy.')
            else:
                row['note'] = 'Staged candidate; physical operation remains unverified.'
        else:
            row['kind'] = target
            row['note'] = ('Built into the matching 6.12 kernel; no duplicate .ko required.'
                           if target == 'built-in' else UNRESOLVED_NOTES.get(
                               name, 'No validated 6.12 candidate selected.'))
        rows[name] = row
    return {'purpose': 'Recovery-only interface and dependency audit; not proof of hardware equivalence.',
            'reference': RECOVERY['REFERENCE'], 'release': release,
            'stock_files': 209, 'stock_load_entries': 199,
            'status_counts': dict(sorted(Counter(r['status'] for r in rows.values()).items())),
            'staged_module_files': stage['module_files'],
            'staged_symbol_versions': stage['symbol_versions'], 'modules': rows}


def markdown(report):
    lines = ['# Recovery-only 5.10 to 6.12 coverage', '',
             f"Reference: [{report['reference'].rsplit('/', 1)[1][:12]}]({report['reference']}).", '',
             f"{report['stock_files']} stock files / {report['stock_load_entries']} stock load entries. "
             f"{report['staged_module_files']} staged 6.12 files (including dependency providers), "
             f"{report['staged_symbol_versions']:,} matching imported-symbol CRCs.", '',
             '**Offline candidates, not a complete or hardware-validated recovery.** '
             'All staged modules require the matching kernel. E1/E2 are unchanged. '
             'An export/alias difference requires review; equal names do not establish '
             'the same data layout or hardware behavior.', '',
             'Status counts: ' + ', '.join(f'{k}={v}' for k, v in report['status_counts'].items()) + '.', '',
             '| Stock file | 6.12 candidate | Status | Export names missing | Note |',
             '| --- | --- | --- | ---: | --- |']
    for name, row in report['modules'].items():
        missing = str(len(row['stock_exports_not_in_candidate'])) if 'stock_exports_not_in_candidate' in row else '-'
        lines.append(f"| `{name}` | `{row['candidate']}` | {row['status']} | {missing} | {row['note']} |")
    return '\n'.join(lines) + '\n'


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('stock', type=Path)
    parser.add_argument('bundle', type=Path)
    parser.add_argument('stage_report', type=Path)
    parser.add_argument('output', type=Path)
    parser.add_argument('--extra-modules', action='append', default=[], type=Path)
    parser.add_argument('--markdown', type=Path)
    args = parser.parse_args()
    if args.output.exists() or (args.markdown and args.markdown.exists()):
        parser.error('reports must use new paths')
    report = audit(args.stock, args.bundle, json.loads(args.stage_report.read_text()), args.extra_modules)
    args.output.write_text(json.dumps(report, indent=2) + '\n')
    if args.markdown:
        args.markdown.write_text(markdown(report))
    print('Recovery stock status:', report['status_counts'])
