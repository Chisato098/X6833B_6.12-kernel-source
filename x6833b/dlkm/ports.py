# SPDX-License-Identifier: GPL-2.0-only
"""Build X6833B vendor_dlkm ports independently from the booted kernel."""
import re

from elftools.elf.elffile import ELFFile

from build import HERE, REPORT, digest, module_export_records, module_versions

PERF = 'drivers/misc/mediatek/performance/fpsgo_v3'
CORE = 'mtk_fpsgo_v3.ko'
ORIGINAL = '76f58db728eb62f020c832f5ede066d601dd64a68b76d6b6585de063492dc4f7'
RULES = '340c451c77f8195878dcbca54131ea496fc36ab99f2dec8207a5100848279d2c'
FPS_PROVIDERS = ('cpufreq_sugov_ext powerhal_cpu_ctrl mtk_cm_mgr_legacy_v1 scheduler '
                 'mtk-dvfsrc mtk_perf_ioctl mediatek-drm ged').split()


def prepare(src, out, mode):
    vendor = src / 'kernel_device_modules-6.12'
    files = {'Kbuild': HERE / 'ports/Kbuild'}
    if mode != 'fps-base':
        raise ValueError('unknown port group')
    root = vendor / PERF
    rules = root / 'BUILD.bazel'
    if digest(rules) != RULES:
        raise ValueError('review FPSGO sources and include paths')
    units = sorted(p.relative_to(root).as_posix() for p in root.rglob('*.c'))
    if len(units) != 13:
        raise ValueError('unexpected FPSGO objects')
    flags = dict.fromkeys(re.findall(r'"(-I[^" ]+)"', rules.read_text().split('copts =')[1]))
    (out / 'ddk.mk').write_text('mtk_fpsgo_v3-y := ' + ' '.join(n[:-2] + '.o' for n in units) +
                                '\nddk-includes := ' + ' '.join(flags) + '\n')
    files.update({n: root / n for n in units})
    files.update({p.relative_to(root).as_posix(): p for p in root.rglob('*.h')})
    return files, FPS_PROVIDERS, {'mtk_fpsgo_v3'}


def functions(path):
    """Compare the relocatable function bytes independently of debug sections."""
    result = {}
    with path.open('rb') as f:
        elf = ELFFile(f)
        texts = {k: s.data() for k, s in enumerate(elf.iter_sections()) if s['sh_flags'] & 4}
        for s in elf.get_section_by_name('.symtab').iter_symbols():
            if s['st_info']['type'] != 'STT_FUNC' or not s['st_size']:
                continue
            start, size = s['st_value'], s['st_size']
            body = texts[s['st_shndx']][start:start + size]
            if len(body) != size:
                raise ValueError('short function')
            result.setdefault(s.name, []).append(body)
    return result


def verify(bundle, out, mode):
    before, after = (bundle / 'modules' / CORE, out / CORE)
    if digest(before) != ORIGINAL:
        raise ValueError('unexpected FPSGO reference')
    ref, rebuilt = (REPORT['read_module'](m) for m in (before, after))
    if any(getattr(ref, k) != getattr(rebuilt, k) for k in ('vermagic', 'aliases', 'firmware', 'softdeps')) or \
            set(ref.depends) != set(rebuilt.depends):
        raise ValueError('changed FPSGO dependency contract')
    original, new = (module_export_records(f) for f in (before, after))
    base, actual = (module_versions(f)[0] for f in (before, after))
    if not original.items() <= new.items() or not base.items() <= actual.items():
        raise ValueError('FPSGO provider ABI mismatch')
    if mode == 'fps-base' and (original != new or actual != base or functions(before) != functions(after)):
        raise ValueError('FPSGO baseline configuration drift')
    return {'reference': ORIGINAL, 'rules': RULES, 'ddk': digest(out / 'ddk.mk'),
            'exports': len(new), 'imports': len(actual)}
