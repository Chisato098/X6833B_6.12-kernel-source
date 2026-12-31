#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Isolated MT6789 VCU codec builds and checks against the shipped BSP."""
from pathlib import Path
import re
import subprocess

from build import HERE, REPORT, digest, module_export_records, module_versions
from ports import functions

DDK = '29614e0e256525fe6f8ab21c9985fc98497bcbf322c3fcf950fce6fe6acb5345'
REFS = {'mtk-vcodec-dec.ko': '9ef991d8a7f7362cd0cf2d197b30d82e421c81812ba6a1b4069a3678d3d4ea2e',
        'mtk-vcodec-enc.ko': '1b4f292f713cc473f6478b54ba8b94ac171eaf1dfc8a90d6193b3f3c5650c9f0'}
PROVIDERS = ('mtk-vcodec-common iommu_gz system_heap mtk_sec_heap mtk-smi-dbg iommu_debug '
             'mtk_slbc thermal_interface mtk-icc-core cpudvfs vip_engine mtk-smi').split()
PROBE_IMPORTS = {'of_find_node_opts_by_path', 'kstrtouint', 'of_machine_compatible_match'}
BASE_COMMIT = 'c0304606b4e581f0ce8849281ff48befc9f38008'
VCU = 'mtk-vcu.ko'
VCU_REF = '55a80451ba16962496297ea7f2ad60c2116c435271a1791a8fdd61086c616681'
OF_IMPORTS = {'of_machine_compatible_match', 'of_property_match_string', 'of_root'}
IOMMU_IMPORTS = {'dma_set_coherent_mask', 'dma_set_mask', 'iommu_get_domain_for_dev'}
IOMMU_FUNCTIONS = {'mtk_vcu_probe', 'mtk_vcu_io_probe', 'mtk_vcu_mmap',
                   'mtk_vcu_unlocked_ioctl', 'mtk_vcu_unlocked_compat_ioctl'}


def verify_transport(bundle, folder, mode):
    """The test driver omits IOMMU setup; keep the real send and receive code."""
    if mode not in ('base', 'target', 'guest-base', 'guest', 'guest-life'):
        raise ValueError('unexpected transport mode')
    old, new = bundle / 'modules' / VCU, folder / VCU
    if digest(old) != VCU_REF:
        raise ValueError('expected the TEST2 VCU reference')
    a, b = (REPORT['read_module'](path) for path in (old, new))
    if (any(getattr(a, key) != getattr(b, key) for key in
            ('vermagic', 'depends', 'aliases', 'softdeps', 'firmware')) or
            module_export_records(old) != module_export_records(new)):
        raise ValueError('transport metadata or exports changed')
    orig, updated = (module_versions(path)[0] for path in (old, new))
    extra = set() if mode.endswith('base') else OF_IMPORTS
    missing = IOMMU_IMPORTS if mode.startswith('guest') else set()
    if (updated.keys() - orig.keys() != extra or orig.keys() - updated.keys() != missing or
            any(updated[k] != orig[k] for k in updated.keys() & orig.keys())):
        raise ValueError('transport imports or CRCs changed')
    ref, now = functions(old), functions(new)
    changed = {n for n in ref.keys() | now.keys() if ref.get(n) != now.get(n)}
    if mode.endswith('base') and changed != (IOMMU_FUNCTIONS if missing else set()):
        raise ValueError('unexpected changes to the transport control build')
    if not mode.endswith('base') and not {'vcu_compare_version', 'vcu_mapping_dm_addr'} <= changed:
        raise ValueError('missing V753 protocol and mapping checks')
    return {'reference': VCU_REF, 'functions': len(now), 'imports': len(updated), 'changed': sorted(changed)}


def reference_sources(src, out, sources):
    # Compile the original files, including __LINE__ in diagnostic calls.
    # Preserve the independent guest probes and the current Kbuild flags.
    for name in ('mtk_vcu.c', 'mtk_vcu.h', 'vdec/vdec_vcu_if.c', 'venc/venc_vcu_if.c',
                 'vdec/vdec_common_if.c', 'venc/venc_common_if.c'):
        if name in sources:
            path = out / 'original' / name
            path.parent.mkdir(parents=True, exist_ok=True)
            ref = BASE_COMMIT + ':' + str(sources[name].relative_to(src))
            path.write_bytes(subprocess.check_output(['git', '-C', src, 'show', ref]))
            sources[name] = path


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
    files['mtk_vcu.h'] = base.parent / 'mtk-vcu/mtk_vcu.h'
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
