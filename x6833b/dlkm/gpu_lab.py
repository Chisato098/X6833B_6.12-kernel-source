# SPDX-License-Identifier: GPL-2.0-only
"""Reproduce the X6833B SSPM and Mali JM builds, keeping virtual hardware separate."""
import re
import subprocess

from build import HERE, REPORT, digest, module_export_records, module_versions
from pair import require
from ports import functions

MALI = 'mali_kbase_mt6789_a16w_jm'
SSPM = 'sspm_v3'
ORIGINAL = {SSPM: '44aebed275a3c922d901f225b080e9ff85b800c76b61f8edd109040d207344d6',
            MALI: 'f217f8c0984c9da700f1536cced2f079c4dcdcd594b03f7c3f706368b1aebedc'}
GPU = 'vendor/mediatek/kernel_modules/gpu/gpu_mali/mali_avalon/a16w_jm'
PLATFORM = 'kernel_device_modules-6.12/drivers/misc/mediatek/sspm/v3'
PROVIDERS = ('mtk_gpufreq_wrapper_legacy mtk_gpu_hal sspm_v3 mtk_gpu_qos ged mrdump').split()
BASE = '63775f6bafe1807d56d3f5ab95697fada6af987c'
SSPM_OF = set(('of_find_property of_get_next_available_child of_machine_compatible_match strcmp of_root '
               'strncmp of_property_match_string of_find_node_opts_by_path strspn').split())


def kbase(root, out, model):
    """Use the same source groups, headers and compiler flags as the MT6789 DDK."""
    midgard = root / 'drivers/gpu/arm/midgard'
    rules = (midgard / 'BUILD.bazel').read_text()
    opts = (root / 'config/cflags.bzl').read_text()
    config = {}
    for name in ('midgard', 'mt6789', 'nomali' if model else 'real_hw'):
        fragment = (root / 'config/fragment' / (name + '.fragment')).read_text()
        config.update(re.findall(r'^(CONFIG_[A-Z0-9_]+)=([ymn])$', fragment, re.M))
    config['CONFIG_MTK_GPU_COMMON_DVFS_SUPPORT'] = 'y'
    flags = re.findall(r'"(-W[^" ]+)"', opts.split('CFLAGS_MODULE = [')[1].split(']')[0])
    flags += ['-D' + line.strip().removesuffix(',')[1:-1] for line in
              opts.split('COPTS_KBASE = [')[1].split(']')[0].splitlines() if line.strip()]
    flags += ['-D' + k + ('_MODULE' if v == 'm' else '') + '=1' for k, v in config.items() if v != 'n']
    headers = re.findall(r'"([a-z_/]+)"', rules.split('includes = [')[1].split(']')[0])
    units = re.findall(r'"([a-z0-9_/]+[.]c)"', rules.split('name = "mali_kbase_{}')[1].split('] + glob(')[0])
    common = 'platform/mtk_platform_common/'
    units += ['platform/mt6789/mali_kbase_config_mt6789.c']
    units += [common + n + '.c' for n in ('mtk_gpu_power_model_sspm_ipi', 'mtk_mfg_counter',
                                           'mtk_platform_common', 'mtk_platform_devfreq_governor')]
    groups = rules.split('conditional_srcs = {')[1].split('local_defines =')[0]
    for name, block in re.findall(r'"(CONFIG_\w+)": \{(.*?)\n        \},', groups, re.S):
        enabled = name in ('CONFIG_DEBUG_FS', 'CONFIG_SYNC_FILE') or config.get(name) == 'y'
        field = str(enabled) + ': ['
        if field in block:
            units.extend(re.findall(r'"([a-z0-9_/]+[.]c)"', block.split(field)[1].split(']')[0]))
    units = list(dict.fromkeys(units))
    require(len(units) == (120 if model else 118), f'unexpected set of {len(units)} kbase units')
    (out / 'ddk.mk').write_text(MALI + '-y := ' + ' '.join(n[:-2] + '.o' for n in units) +
                               '\nddk-flags := ' + ' '.join(flags) + '\nddk-headers := ' +
                               ' '.join('-I$(src)/' + h for h in headers) + '\n')
    files = {name: midgard / name for name in units}
    for prefix, directory in (('', midgard), ('arm-include/', root / 'include'),
                              ('arbitration/', midgard.parent / 'arbitration')):
        files.update({prefix + str(p.relative_to(directory)): p for p in directory.rglob('*.h')})
    return files


def prepare(src, out, mode):
    files = {'Kbuild': HERE / 'gpu/Kbuild'}

    def reference(unit):
        if mode.endswith('-base'):
            original = out / 'reference' / unit
            original.parent.mkdir(exist_ok=True)
            ref = BASE + ':' + str(files[unit].relative_to(src))
            original.write_bytes(subprocess.check_output(['git', '-C', src, 'show', ref]))
            files[unit] = original

    if mode == 'peer':
        for n in ('virt-sspm.c', 'virt-gpu-mem.c'):
            files[n] = HERE / 'gpu' / n
        return files, [SSPM], {'tinysys-scmi', 'virt-gpu-mem'}
    if mode in ('sspm', 'sspm-base'):
        files.update({p.name: p for p in (src / PLATFORM).glob('*.[ch]')})
        reference('sspm_reservedmem.c')
        return files, ['tinysys-scmi'], {SSPM}
    require(mode in ('mali', 'mali-base', 'model', 'model-base'), 'unknown GPU build')
    files.update(kbase(src / GPU, out, mode.startswith('model')))
    reference('mali_kbase_core_linux.c')
    return files, PROVIDERS, {MALI}


def verify(bundle, out, mode):
    if mode == 'peer':
        name = 'tinysys-scmi.ko'
        expected = module_export_records(bundle / 'modules' / name)
        del expected['scmi_tinysys_slbc_ctrl']
        require(module_export_records(out / name) == expected and
                not module_export_records(out / 'virt-gpu-mem.ko'), 'unexpected virtual SCMI exports')
        return {'fixture': True, 'scmi': sorted(expected)}
    name = SSPM if mode.startswith('sspm') else MALI
    before, after = (d / (name + '.ko') for d in (bundle / 'modules', out))
    require(digest(before) == ORIGINAL[name], 'wrong BSP GPU reference')
    old, new = (REPORT['read_module'](p) for p in (before, after))
    a, b = (module_versions(p)[0] for p in (before, after))
    if mode.startswith('model'):
        return {'fixture': True, 'imports': len(b)}
    require(old.aliases == new.aliases and set(old.depends) == set(new.depends) and
            old.vermagic == new.vermagic and module_export_records(before) == module_export_records(after),
            'GPU dependencies or exports changed')
    extra = SSPM_OF if mode == 'sspm' else set()
    require(a.items() <= b.items() and b.keys() - a.keys() == extra,
            f'import drift: added={b.keys()-a.keys()}, removed={a.keys()-b.keys()}')
    orig, actual = functions(before), functions(after)
    changed = sorted(n for n in orig.keys() | actual.keys() if orig.get(n) != actual.get(n))
    expected = {'sspm': ['sspm_reserve_memory_init'], 'mali': ['kbase_platform_device_probe']}
    require(changed == expected.get(mode, []), f'changed {len(changed)} functions: {changed[:25]}')
    return {'reference': ORIGINAL[name], 'functions': len(actual), 'changed': changed}
