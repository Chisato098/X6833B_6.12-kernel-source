# SPDX-License-Identifier: GPL-2.0-only
"""Build X6833B vendor_dlkm ports independently from the booted kernel."""
import hashlib
import json
import re
import subprocess

from elftools.elf.elffile import ELFFile

from build import HERE, REPORT, digest, module_export_records, module_versions

PERF = 'drivers/misc/mediatek/performance/fpsgo_v3'
CORE = 'mtk_fpsgo_v3.ko'
ORIGINAL = '76f58db728eb62f020c832f5ede066d601dd64a68b76d6b6585de063492dc4f7'
RULES = '340c451c77f8195878dcbca54131ea496fc36ab99f2dec8207a5100848279d2c'
BASE_COMMIT = '4e0b7dac91178604e0f1a10dd123c2d7f1b13cd9'
FPS_PROVIDERS = ('cpufreq_sugov_ext powerhal_cpu_ctrl mtk_cm_mgr_legacy_v1 scheduler '
                 'mtk-dvfsrc mtk_perf_ioctl mediatek-drm ged').split()
PERF_MODES = ('pnp', 'perf', 'perf-test')
GC_MODES = ('gc', 'gc-test')
GC_PROVIDERS = ['mtk_disp_notify', 'transsion_tranlog']
BOARD_TESTS = {'tran-sched-probe', 'scp-audio-iter-test', 'fs3001-lifecycle-test'}
SCP_TESTS = {'virt-fmeter': {'clk_common'}, 'virt-scp': {'scp'}, 'virt-rv': {'scp'},
             'virt-mailbox': {'mtk_scp_audiocommon'},
             'virt-speaker': {'mtk_scp_audio', 'scp', 'mtk_tinysys_ipi'}}
TINYSYS = {'scp.ko': '5c6f82b79470b96550a56dcdaabd3e033116ffc87e59e863134526a3d72ff4c9',
           'mtk-scp-audio.ko': 'f6068b893216d63d748e244d135ffa2883abaa5088517e798b33762ccba6ab0a',
           'mtk-scp-audiocommon.ko': 'f04a6adc7616e777488c76bfcc0bd0151f6a6fd9af010e75c71a703624d04d5a',
           'audio_ipi.ko': '183e1993b83f9e4f918d132521672d793c97b7691adf778c365b08009010e218'}
AUDIO_IMPORTS = set(('hook_scp_ipi_queue_recv_msg_handler is_audio_mbox_init_done is_scp_ready '
                      'scp_A_register_notify scp_audio_ipi_registration scp_get_reserve_mem_phys '
                      'scp_get_reserve_mem_size scp_get_reserve_mem_virt scp_send_message '
                      'delayed_work_timer_fn __srcu_read_lock __srcu_read_unlock synchronize_srcu '
                      '__module_get kthread_stop blocking_notifier_chain_register '
                      'blocking_notifier_chain_unregister blocking_notifier_call_chain').split())
AUDIO_EXPORTS = {'audio_scp_register_client', 'audio_scp_unregister_client', 'audio_task_unregister_callback'}
# The original pair has no speaker module. The reference in TINYSYS came
# from the TEST2 board build, and was never shipped in its late image.
SPEAKER = 'mtk-scp-audio.ko'
SPEAKER_ABI = '175efba1caffc7c430b9239cb88e9aeadebfecd1192b3ed0ee0fef82579b0002'


def transport_first(order):
    """The 5.10 audio IPC device requires the SCP mailbox as a hard dependency."""
    names = list(order)
    names.remove('mtk-scp-audiocommon.ko')
    names.insert(names.index('audio_ipi.ko'), 'mtk-scp-audiocommon.ko')
    return names


def prepare(src, out, mode):
    vendor = src / 'kernel_device_modules-6.12'
    files = {'Kbuild': HERE / 'ports/Kbuild'}
    if mode == 'scp-test':
        for n in SCP_TESTS:
            files[n + '.c'] = HERE / 'ports' / (n + '.c')
        return files, ['clk-common', 'scp', 'mtk-scp-audiocommon', 'mtk-scp-audio',
                       'mtk_tinysys_ipi'], set(SCP_TESTS)
    if mode == 'board-test':
        for n in sorted(BOARD_TESTS):
            files[n + '.c'] = HERE.parent / 'tests' / (n + '.c')
        return files, ['fair'], BOARD_TESTS
    if mode in GC_MODES:
        storage = vendor / 'drivers/misc/transsion/storage'
        for n in ('dev_gc.c', 'defrag_gc_ko.c', 'x6833b_gc.h'):
            files[n] = storage / n
        if mode == 'gc-test':
            for n in ('gc_ram.h', 'gc_events.h'):
                files[n] = HERE / 'ports' / n
        return files, GC_PROVIDERS, {'dev_gc', 'defrag_gc_ko'}
    if mode not in ('fps-base', 'fps', 'fps-test', *PERF_MODES):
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
    names = {'mtk_fpsgo_v3'}
    if mode == 'fps-base':
        # Reproduce the pre-port BSP even after the provider gains new APIs.
        for unit in ('fbt/src/xgf.c', 'fstb/fstb.c', 'fbt/src/fbt_cpu.c'):
            old = out / 'reference' / unit
            old.parent.mkdir(exist_ok=True, parents=True)
            ref = BASE_COMMIT + ':' + str((root / unit).relative_to(src))
            old.write_bytes(subprocess.check_output(['git', '-C', src, 'show', ref]))
            files[unit] = old
    else:
        for n in ('fpsgo.c', 'frame_time.h'):
            files[n] = vendor / 'drivers/misc/transsion/fpsgo' / n
        names.add('fpsgo')
    if mode in PERF_MODES:
        files['pnpmgr.c'] = vendor / 'drivers/misc/transsion/pnpmgr/pnpmgr.c'
        names.add('pnpmgr')
    if mode in ('perf', 'perf-test'):
        files['tran_fre.c'] = vendor / 'drivers/misc/transsion/tran_fre/tran_fre.c'
        names.add('tran_fre')
    if mode in ('fps-test', 'perf-test'):
        files['fps_test.c'] = HERE / 'ports/fps_test.c'
        names.add('fps_test')
    if mode == 'perf-test':
        files['perf_test.c'] = HERE / 'ports/perf_test.c'
        names.add('perf_test')
    return files, FPS_PROVIDERS, names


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


def speaker_contract(obj, exports, imports):
    """Pin the 17 original exports and the complete revised PCM import table."""
    abi = {'exports': exports, 'imports': imports, 'aliases': obj.aliases,
           'depends': sorted(obj.depends), 'vermagic': obj.vermagic}
    if hashlib.sha256(json.dumps(abi, sort_keys=True).encode()).hexdigest() != SPEAKER_ABI:
        raise ValueError('unexpected SCP PCM provider contract')
    return {'reference': TINYSYS[SPEAKER], 'exports': len(exports), 'transports': abi['depends']}


def verify_providers(bundle, out):
    result = {}
    for name, h in TINYSYS.items():
        before, after = bundle / 'modules' / name, out / name
        exports = module_export_records(after)
        actual = REPORT['read_module'](after)
        if name == SPEAKER:
            result[name] = speaker_contract(actual, exports, module_versions(after)[0])
            if not before.exists() and not before.is_symlink():
                continue
        ref_exports = module_export_records(before)
        extras = AUDIO_EXPORTS if name == 'audio_ipi.ko' else set()
        if digest(before) != h or not ref_exports.items() <= exports.items() or \
                exports.keys() - ref_exports.keys() != extras:
            raise ValueError('unexpected provider or export contract: ' + name)
        ref = REPORT['read_module'](before)
        if name == SPEAKER:
            required = {'audio_scp_register_client', 'audio_scp_unregister_client', 'mtk_ipi_register',
                        'mtk_ipi_unregister', 'audio_task_register_callback', 'audio_task_unregister_callback',
                        'disable_irq', 'enable_irq', 'synchronize_srcu', 'snd_soc_unregister_component',
                        'gen_pool_avail', 'gen_pool_destroy', 'is_audio_mbox_init_done'}
            before_api, after_api = (module_versions(p)[0] for p in (before, after))
            if set(ref.depends) != set(actual.depends) or ref.aliases != actual.aliases or \
                    ref.vermagic != actual.vermagic or not required <= after_api.keys() or \
                    {'scp_A_register_notify', 'tasklet_setup'} & after_api.keys() or \
                    any(after_api[k] != before_api[k] for k in after_api.keys() & before_api.keys()):
                raise ValueError('unexpected SCP PCM lifecycle or ABI')
            continue
        if name == 'mtk-scp-audiocommon.ko':
            legacy = {s.replace('scp-audio-mbox', 'scp_audio_mbox') for s in ref.aliases}
            if set(actual.depends) != set(ref.depends) or set(actual.aliases) != set(ref.aliases) | legacy or \
                    not {'free_irq', 'misc_deregister', 'mtk_mbox_probe', 'mtk_mbox_write_hd'} <= \
                    module_versions(after)[0].keys() or actual.vermagic != ref.vermagic:
                raise ValueError('wrong audio mailbox binding or lifecycle')
            result[name] = {'reference': h, 'aliases': sorted(actual.aliases)}
            continue
        if name == 'audio_ipi.ko':
            old, new = (module_versions(p)[0] for p in (before, after))
            if set(actual.depends) != {'adsp', 'scp', 'mtk_scp_audiocommon'} or \
                    actual.vermagic != ref.vermagic or actual.aliases != ref.aliases or \
                    new.keys() - old.keys() != AUDIO_IMPORTS or old.keys() - new.keys() != {'__flush_workqueue'} or \
                    any(new[k] != old[k] for k in new.keys() & old.keys()):
                raise ValueError('unexpected audio IPI transport or ABI')
            with after.open('rb') as f:
                symbols = ELFFile(f).get_section_by_name('.symtab')
                size = symbols.get_symbol_by_name('g_audio_task_info')[0]['st_size']
            if size != 264:
                raise ValueError('wrong audio HAL task table')
            result[name] = {'reference': h, 'hal_bytes': size, 'transports': sorted(actual.depends)}
            continue
        if set(ref.depends) != set(actual.depends) or ref.aliases != actual.aliases or \
                ref.vermagic != actual.vermagic or module_versions(before) != module_versions(after):
            raise ValueError('unexpected tinysys provider ABI: ' + name)
        old, new = functions(before), functions(after)
        if old != new:
            raise ValueError('configuration drift in ' + name)
        result[name] = {'reference': h, 'functions': len(old)}
    return result


def verify(bundle, out, mode):
    if mode == 'scp-test':
        for n, providers in SCP_TESTS.items():
            m = REPORT['read_module'](out / (n + '.ko'))
            if set(m.depends) != providers or module_export_records(m.path):
                raise ValueError('unexpected SCP test interface: ' + n)
        return {'fixtures': sorted(SCP_TESTS)}
    if mode == 'board-test':
        for n in BOARD_TESTS:
            m = REPORT['read_module'](out / (n + '.ko'))
            if m.depends != (('fair',) if n == 'tran-sched-probe' else ()):
                raise ValueError('unexpected test provider for ' + n)
        return {'fixtures': sorted(BOARD_TESTS)}
    if mode in GC_MODES:
        dev, coord = (out / name for name in ('dev_gc.ko', 'defrag_gc_ko.ko'))
        if module_export_records(dev) or \
                module_export_records(coord) or REPORT['read_module'](dev).depends or \
                set(REPORT['read_module'](coord).depends) != set(GC_PROVIDERS):
            raise ValueError('unexpected storage ABI')
        imports = set(module_versions(dev)[0])
        if not {'platform_device_register_full', 'platform_device_unregister'} <= imports or \
                not {'__platform_driver_register', 'platform_driver_unregister'} <= \
                set(module_versions(coord)[0]):
            raise ValueError('missing storage rendezvous')
        hw = {'ufshcd_query_attr_retry', 'ufshcd_read_desc_param', 'scsi_device_lookup',
              'platform_bus_type', 'bus_register_notifier'}
        if mode == 'gc' and (not hw <= imports or b'gc-ram' in dev.read_bytes() or
                             b'parmtype=event:' in coord.read_bytes()):
            raise ValueError('missing hardware binding or test code in production')
        if mode == 'gc-test' and (hw & imports or b'gc-ram' not in dev.read_bytes()):
            raise ValueError('RAM supplier must not access the platform bus or UFS')
        return {'storage': mode, 'providers': GC_PROVIDERS, 'imports': len(imports)}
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
    if mode != 'fps-base':
        extras = {'x6833b_frame_register', 'x6833b_frame_unregister'}
        companions = ['fpsgo']
        if mode in PERF_MODES:
            extras.update(('x6833b_fbt_setting', 'x6833b_fstb_setting',
                           'x6833b_forecast_register', 'x6833b_forecast_unregister'))
            companions.append('pnpmgr')
        if mode in ('perf', 'perf-test'):
            companions.append('tran_fre')
        if mode == 'perf-test':
            extras.update(('x6833b_test_frame', 'x6833b_test_target'))
        if new.keys() - original.keys() != extras:
            raise ValueError('unexpected FPSGO extension')
        for name in companions:
            if REPORT['read_module'](out / (name + '.ko')).depends != ('mtk_fpsgo_v3',):
                raise ValueError('wrong provider: ' + name)
    return {'reference': ORIGINAL, 'rules': RULES, 'ddk': digest(out / 'ddk.mk'),
            'exports': len(new), 'imports': len(actual)}
