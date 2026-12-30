#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Check X6833B offline candidates, including conflicts across boot and vendor_dlkm."""

import argparse
from functools import cache
import json
from pathlib import Path
import runpy

from module_abi import SIGNATURE, check_versions, module_versions, read_symvers, verify_signatures


REPORT = runpy.run_path(str(Path(__file__).with_name('report-bsp.py')))
normalize = REPORT['module_name']

# Keep each MT6789 consumer with its actual provider. Several generic modules
# are present in the same dist and export overlapping symbols, even when they
# match the old filename. Other replacements are candidates for hardware tests.
REPLACEMENTS = {
    'mtk-swpm-perf-arm-pmu': 'mtk-swpm-perf-arm-pmu-legacy',
    'mtk-swpm': 'mtk-swpm-legacy',
    'mtk-swpm-dbg-common-v1': 'mtk-swpm-dbg-common-v1-legacy',
    'mtk-lpm': 'mtk-lpm-legacy',
    'mtk-lpm-dbg-common-v1': 'mtk-lpm-dbg-common-v1-legacy',
    'mtk-lpm-plat-v1': 'mtk-lpm-plat-v1-legacy',
    'mtk-lpm-dbg-mt6789': 'mtk-lpm-dbg-mt6789-legacy',
    'mtk_cm_ipi': 'mtk_cm_ipi_legacy_v1',
    'mtk_cm_mgr': 'mtk_cm_mgr_legacy_v1',
    'mtk_gpufreq_wrapper': 'mtk_gpufreq_wrapper_legacy',
    'mali_kbase_mt6789': 'mali_kbase_mt6789_a16w_jm',
    'mali_mgm_mt6789': 'mali_mgm_mt6789_a16w_jm',
    'mali_prot_alloc_mt6789': 'mali_prot_alloc_mt6789_a16w_jm',
    'mtk_mm_heap': 'system_heap',
    'mtk-vcodec-dec-v1': 'mtk-vcodec-dec',
    'mtk-vcodec-enc-v1': 'mtk-vcodec-enc',
    'mtk_fpsgo': 'mtk_fpsgo_v3',
    'camera_rsc_isp60': 'camera_rsc_isp6s',
    'transsion_touch': 'x6833b-nvt',
    'tran_drm_panel_i2c': 'panel-x6833b',
    'nt36672e_fhdp_dsi_vdo_hx_hx_120hz_x6833b': 'panel-x6833b',
    'ili7807s_fhdp_dsi_vdo_txd_boe_120hz_x6833b': 'panel-x6833b',
}


def select(names, modules, magic, builtin):
    rows, roots = {}, []
    for name in names:
        stem = name.removesuffix('.ko')
        target = REPLACEMENTS.get(stem, stem)
        # Older BSPs omit the board GPUEB target entirely. Keep that case
        # unresolved until its 6.12 provider is present in this bundle.
        if stem == 'gpueb' and 'mtk_gpueb' in modules:
            target = 'mtk_gpueb'
        key = normalize(target)
        if key not in modules:
            if stem in REPLACEMENTS:
                raise ValueError(f'{name}: missing MT6789 replacement {target}')
            rows[name] = 'built-in' if name in builtin else 'unresolved'
            continue
        chosen = REPORT['choose_module'](key, modules, magic)
        rows[name] = chosen.path.name
        roots.append(key)
    return rows, roots


def stock_lists():
    lists = {label: REPORT['read_list'](label) for label in (
        *REPORT['LISTS'], 'vendor_dlkm.insmod', 'vendor_dlkm.optional')}
    main, rc, other = (set(lists['vendor_dlkm.' + kind]) for kind in ('load', 'insmod', 'optional'))
    if (main & rc != {'fpsgo.ko', 'tran_fre.ko'} or (main | rc) & other or
            len(main | rc | other) != 202):
        raise ValueError('expected the X6833B vendor inventory including the two repeated RC requests')
    return lists


def validate(bundle, modules=None):
    if modules is None:
        modules = REPORT['inventory']([bundle / 'modules'])
    magic, = {m.vermagic for group in modules.values() for m in group}
    release = (bundle / 'kernel.release').read_text().strip()
    if magic.split()[0] != release or 'x6833b-bsp' not in release or 'modversions' not in magic.split():
        raise ValueError('a single versioned X6833B BSP is required')
    cert = (bundle / 'module-cert.x509').read_bytes()
    REPORT['check_image'](bundle / 'Image.gz', release, cert)
    REPORT['check_boot_config']((bundle / 'kernel.config').read_text().splitlines())
    REPORT['check_mtk_socinfo'](modules, magic)
    builtin = {Path(s).name for s in (bundle / 'modules.builtin').read_text().splitlines()}
    versions = read_symvers(bundle / 'vmlinux.symvers')
    result = {'release': release, 'purpose': 'Offline analysis only. Do not use as modules.load.',
              'stock': {}, 'checks': {}}
    groups = {}
    for label, names in stock_lists().items():
        rows, roots = select(names, modules, magic, builtin)
        result['stock'][label] = rows
        groups[label] = roots
        print(f'{label}: {len(roots)}/{len(rows)} candidate entries, '
              f'{list(rows.values()).count("built-in")} built-in, '
              f'{list(rows.values()).count("unresolved")} unresolved', flush=True)
    groups['boot+dlkm'] = groups['vendor_boot.load'] + groups['vendor_dlkm.load']
    groups['vendor_dlkm.all'] = (groups['vendor_dlkm.load'] + groups['vendor_dlkm.insmod'] +
                                 groups['vendor_dlkm.optional'])
    groups['boot+all'] = groups['vendor_boot.load'] + groups['vendor_dlkm.all'] + ['mtk_battery_manager']
    all_modules = {}
    # The same immutable bundle is checked in several independent load orders.
    read_versions = cache(module_versions)
    for label, roots in groups.items():
        order, errors = REPORT['dependency_order'](roots, modules, magic, label)
        if errors:
            raise ValueError('\n'.join(errors))
        selected = [REPORT['choose_module'](key, modules, magic) for key in order]
        REPORT['check_board_bindings'](selected)
        count, errors = check_versions(selected, versions, read_versions)
        if errors:
            raise ValueError('\n'.join(errors[:30]))
        result['checks'][label] = {'symbol_versions': count,
                                   'dependency_order': [m.path.name for m in selected]}
        all_modules.update(zip(order, selected))
        print(f'{label}: {len(selected)} modules, {count} symbol versions OK', flush=True)
    for key in ('met', 'met_mcupm_api'):
        if 'mcupm' not in all_modules[key].depends or 'mcupm_v3' in all_modules[key].depends:
            raise ValueError(f'{key}: expected the MT6789 MCUPM v2 provider')
    heap = all_modules['system_heap'].path.read_bytes()
    if not all(name + b'\0' in heap for name in (b'mtk_mm', b'mtk_mm-uncached', b'system-uncached')):
        raise ValueError('system_heap lacks the MediaTek multimedia heaps')
    atomic = all_modules['atomic_info']
    imports, _ = read_versions(atomic.path)
    if atomic.depends != ('tran_rhi',) or 'get_total_gc_count' not in imports:
        raise ValueError('atomic_info: missing Transsion GC provider')
    tfa = all_modules['snd_soc_tfa98xx']
    _, exports = read_versions(tfa.path)
    if (tfa.depends != ('mtk_sp_spk_amp',) or 'i2c:tfa9874' not in tfa.aliases or
            set(exports) != {'tfa98xx_i2c_probe', 'tfa98xx_i2c_remove'}):
        raise ValueError('unexpected TFA9874 binding or exports')
    signed = [m.path for m in all_modules.values() if m.path.read_bytes().endswith(SIGNATURE)]
    if all_modules['zram'].path not in signed:
        raise ValueError('expected signed zram from the base kernel')
    verify_signatures(signed, cert)
    result['signed'] = sorted(p.name for p in signed)
    result['modules'] = sorted(m.path.name for m in all_modules.values())
    return result


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('bundle', type=Path)
    parser.add_argument('output', type=Path, help='new JSON analysis report')
    args = parser.parse_args()
    report = validate(args.bundle)
    with args.output.open('x') as stream:
        json.dump(report, stream, indent=2)
        stream.write('\n')
