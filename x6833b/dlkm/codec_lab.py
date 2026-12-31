#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Isolated MT6789 VCU codec builds and checks against the shipped BSP."""
from pathlib import Path
import re

from build import HERE, REPORT, digest, module_export_records, module_versions
from ports import functions

DDK = '29614e0e256525fe6f8ab21c9985fc98497bcbf322c3fcf950fce6fe6acb5345'
REFS = {'mtk-vcodec-dec.ko': '9ef991d8a7f7362cd0cf2d197b30d82e421c81812ba6a1b4069a3678d3d4ea2e',
        'mtk-vcodec-enc.ko': '1b4f292f713cc473f6478b54ba8b94ac171eaf1dfc8a90d6193b3f3c5650c9f0'}
PROVIDERS = ('mtk-vcodec-common iommu_gz system_heap mtk_sec_heap mtk-smi-dbg iommu_debug '
             'mtk_slbc thermal_interface mtk-icc-core cpudvfs vip_engine mtk-smi').split()
PROBE_IMPORTS = {'of_find_node_opts_by_path', 'kstrtouint', 'of_machine_compatible_match'}


def prepare(src, out, mode):
    base = src / 'kernel_device_modules-6.12/drivers/media/platform/mtk-vcodec'
    rules = base / 'BUILD.bazel'
    if mode not in ('base', 'target', 'guest', 'guest-base') or digest(rules) != DDK:
        raise ValueError('review VCU codec build rules')
    files = {'Kbuild': HERE / 'codec/Kbuild'}
    for name, count in zip(REFS, (9, 8)):
        section = rules.read_text().split(f'name = "{Path(name).stem}",')[1]
        units = re.findall(r'"([\w/]+\.c)"', section.split('"CONFIG_MTK_TINYSYS_VCP_SUPPORT"')[0])
        if len(units) != len(set(units)) or len(units) != count:
            raise ValueError('review VCU compilation units')
        files.update({n: base / n for n in units})
    files.update({str(f.relative_to(base)): f for f in sorted(base.rglob('*.h'))})
    if mode.startswith('guest'):
        files.update({side + '_probe.c': HERE / 'codec/probe.c' for side in ('dec', 'enc')})
    return files, PROVIDERS, {Path(n).stem for n in REFS}


def verify(bundle, folder, mode):
    contract = {}
    for name, pinned in REFS.items():
        old, new = bundle / 'modules' / name, folder / name
        if digest(old) != pinned:
            raise ValueError('wrong BSP: ' + name)
        a, b = (REPORT['read_module'](path) for path in (old, new))
        if (any(getattr(a, key) != getattr(b, key) for key in
                ('vermagic', 'depends', 'aliases', 'softdeps', 'firmware')) or
                module_export_records(old) != module_export_records(new)):
            raise ValueError('codec dependencies or exports changed: ' + name)
        orig, updated = (module_versions(path)[0] for path in (old, new))
        extra = PROBE_IMPORTS if mode.startswith('guest') else set()
        if not orig.items() <= updated.items() or updated.keys() - orig.keys() != extra:
            raise ValueError(f'{name}: changed symbol versions: {sorted(orig.keys() ^ updated.keys())}')
        ref, now = functions(old), functions(new)
        changed = sorted(k for k in ref.keys() | now.keys() if ref.get(k) != now.get(k))
        if mode.endswith('base') and changed != (['request'] if mode == 'guest-base' else []):
            raise ValueError(f'{name} differs from BSP: {changed}')
        contract[name] = {'reference': pinned, 'imports': len(updated), 'providers': len(b.depends),
                          'functions': len(now), 'changed': changed}
    return contract
