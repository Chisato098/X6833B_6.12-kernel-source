#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Compile available implementations for the 17-port backlog; never run tests/stage.

Missing implementations are explicit failures, not empty .ko files. A newer
reference driver can be compiled but is never counted as stock-equivalent.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
import os
from pathlib import Path
import re
import runpy
import subprocess
import sys


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def candidate_dependencies(specs, name, active=()):
    if name in active:
        raise ValueError('cyclic candidate dependencies: ' + ' -> '.join((*active, name)))
    if name not in specs:
        raise ValueError('missing candidate dependency: ' + name)
    result = set()
    for dependency in specs[name].get('candidate_providers', []):
        result.add(dependency)
        result.update(candidate_dependencies(specs, dependency, (*active, name)))
    return result


def build_layers(specs):
    # Validate the entire graph before starting tools or creating outputs.
    closures = {name: candidate_dependencies(specs, name) for name in specs}
    done, pending, layers = set(), set(specs), []
    while pending:
        ready = sorted(name for name in pending if closures[name] <= done)
        if not ready:
            raise ValueError('unresolvable candidate dependency graph')
        layers.append(ready)
        done.update(ready)
        pending.difference_update(ready)
    return layers


def plan(src):
    v = src / 'kernel_device_modules-6.12'
    d = v / 'drivers'
    power = d / 'power/supply'
    fp = d / 'input/fingerprint/tran_common_v2'
    gp = d / 'gpu/mediatek/gpueb'
    haptic = d / 'misc/fs3xxx_haptic'
    sched = d / 'misc/transsion/tran_sched'
    keys = d / 'misc/transsion/tran_expand_key'
    spmi = d / 'spmi'
    meta = d / 'misc/mediatek/usb/usb_meta'
    mmc = d / 'mmc/host'
    specs = {
        'fair.ko': dict(sources=[sched / 'fair.c'], headers=list(sched.glob('*.h'))),
        'meta.ko': dict(module_name='meta', sources=[meta / 'usb_meta.c'],
                        headers=list(meta.glob('*.h')),
                        includes=[src / 'drivers/usb/gadget/function']),
        'spmi-mtk-pmif.ko': dict(module_name='spmi-mtk-pmif',
            sources=[spmi / 'spmi-mtk-pmif-core.c', spmi / 'spmi-mtk-debug.c'],
            headers=[spmi / 'spmi-mtk.h'],
            includes=[spmi, v / 'include', d / 'misc/mediatek/include']),
        'fs3xxx_haptic.ko': dict(module_name='fs3xxx_haptic',
            sources=[haptic / n for n in ('fshaptic.c', 'fshaptic3001.c', 'fs3001_stream.c', 'fs3001_ff.c')],
            headers=list(haptic.glob('*.h'))),
        'gpueb.ko': dict(module_name='mtk_gpueb',
            sources=[gp / n for n in ('gpueb.c', 'gpueb_ipi.c', 'gpueb_logger.c',
                'gpueb_plat_service.c', 'gpueb_reserved_mem.c', 'gpueb_gpumpu.c',
                'gpueb_hwvoter_dbg.c', 'gpueb_debug.c', 'gpueb_timesync.c',
                'ghpm_wrapper.c', 'ghpm_debug.c')],
            headers=list((gp / 'include').glob('*.h')),
            includes=[v / 'include', d / 'misc/mediatek/include/mt-plat'],
            forced_headers=[v / 'include/linux/soc/mediatek/mtk_sip_svc.h'],
            providers=['mtk-mbox.ko', 'mtk_tinysys_ipi.ko']),
        'tran_fp.ko': dict(module_name='tran_fp_v2',
            sources=[fp / 'tran_fp_main.c', fp / 'tran_fp_ext.c',
                     fp / 'mtk/transsion/transsion_fp_cust.c'],
            headers=[*fp.glob('*.h'), *(fp / 'mtk/transsion').glob('*.h')],
            includes=[v / 'include', d / 'spi', d / 'misc/mediatek/include',
                d / 'misc/mediatek/include/mt-plat', src / 'drivers/regulator',
                d / 'gpu/drm/mediatek/mediatek_v2',
                d / 'tee/gud/510/MobiCoreDriver/public'],
            providers=['mtk_disp_notify.ko', 'spi-mt65xx.ko', 'mcDrvModule.ko'],
            support_providers=['rs4_tee_sched'],
            reference_only=True),
        'rfc_ta.ko': dict(sources=[power / 'rfc_ta.c'],
            headers=[power / n for n in ('tran_rfc_bus.h', 'charger_class.h', 'charger_transsion.h')] +
                    [power / 'prop_ta_class/prop_ta_class.h'],
            providers=['prop_ta_class.ko', 'charger_class.ko'],
            integration_pending=['Real exclusive bus/factory/protection owner and authentication support are required; physical communication is refused without the owner.']),
        'pca_rfc_ta.ko': dict(sources=[power / 'pca_rfc_ta.c'],
            headers=[power / 'adapter_class.h', power / 'prop_ta_class/prop_ta_class.h'],
            providers=['adapter_class.ko', 'prop_ta_class.ko', 'mtk_pd_adapter.ko'],
            runtime_support_candidates=['adapter_class'],
            integration_pending=['Requires drained adapter-class candidate for runtime, actual RFC bus/authentication and factory reporting; no private USB-switch offsets or manufactured authentication.']),
        'tran_battery_aging.ko': dict(sources=[power / 'tran_battery_aging.c'],
            headers=[power / 'tran_battery_aging.h'],
            integration_pending=['Real charger/gauge must register the typed snapshot provider; no fake qmax/plug data.']),
        'tran_chg.ko': dict(sources=[power / 'tran_chg.c'],
            headers=[power / n for n in ('tran_chg.h', 'tran_charge_account.h', 'tran_battery_aging.h', 'charger_class.h', 'charger_transsion.h')],
            providers=['charger_class.ko'], candidate_providers=['tran_battery_aging.ko'],
            integration_pending=['Requires calibrated JEITA/PCB properties, real thermal/gauge providers and owned persistent plug counter; no production DT changes.']),
        'tran_auto_test.ko': dict(sources=[power / 'tran_auto_test.c'],
            headers=[power / n for n in ('tran_chg.h', 'tran_auto_test.h', 'charger_class.h', 'adapter_class.h')],
            providers=['charger_class.ko', 'adapter_class.ko', 'mtk_pd_adapter.ko'],
            candidate_providers=['tran_chg.ko'],
            runtime_support_candidates=['adapter_class'],
            integration_pending=['Unsupported vendor-only measurements return errors, not fabricated data; factory/sysfs/PD integration needs combined tests.']),
        'tran_expand_key.ko': dict(sources=[keys / 'tran_expand_key.c'],
            headers=[keys / 'tran_expand_key.h', d / 'misc/transsion/tranlog/tranlog.h'],
            includes=[v / 'include', d / 'misc/mediatek/include'],
            providers=['transsion_tranlog.ko', 'mrdump.ko'],
            integration_pending=['Experimental DT and PMIC/input/monitor ownership need combined tests; never exercise reboot on physical hardware as a fixture.']),
        'tran_otg.ko': dict(sources=[power / 'tran_otg.c'],
            headers=[power / n for n in ('tran_otg.h', 'tran_chg.h', 'tran_usb_owner.h', 'charger_class.h', 'charger_transsion.h', 'adapter_class.h')],
            providers=['charger_class.ko', 'adapter_class.ko', 'mtk_pd_adapter.ko'],
            candidate_providers=['tran_chg.ko', 'usb_switch.ko'], runtime_support_candidates=['adapter_class'],
            integration_pending=['Real source-role/pinctrl/IIO/calibrated limits and connector arbitration need combined tests; no physical source test.']),
        'usb_switch.ko': dict(sources=[power / 'usb_switch.c'],
            headers=[power / n for n in ('tran_usb_owner.h', 'tran_rfc_bus.h', 'charger_class.h', 'charger_transsion.h')],
            providers=['charger_class.ko'], candidate_providers=['rfc_ta.ko'],
            integration_pending=['Requires actual main-controller OVP/bypass/protection guard, verified pin routing and combined ownership/fault tests; no implicit guardian permission.']),
        'mtk-mmc-autok.ko': dict(sources=[mmc / 'mtk-mmc-autok.c'],
            headers=[mmc / 'mtk-mmc-autok.h'], includes=[src / 'drivers/mmc/host'],
            integration_pending=['New typed 18-export implementation, not a legacy private struct overlay; actual MMC bridge, DVFS owner, eye-margin and fault integration still require validation.']),
    }
    for protocol in ('hvdcp20', 'tc30'):
        name = 'mtk_tran_' + protocol
        specs[name + '.ko'] = dict(module_name=name,
            sources=[power / (name + '_driver.c'), power / 'tran_fastcharge_algorithm.c'],
            headers=[power / n for n in ('tran_fastcharge_algorithm.h', 'tran_fastcharge_voltage.h',
                'tran_usb_owner.h', 'tran_chg.h', 'tran_auto_test.h', 'charger_class.h', 'mtk_charger_algorithm_class.h')],
            providers=['charger_class.ko', 'mtk_charger_algorithm_class.ko'],
            support_providers=['tran_fastcharge_voltage'], candidate_providers=['usb_switch.ko', 'tran_auto_test.ko'],
            runtime_support_candidates=['mtk_charger_algorithm_class', 'adapter_class'],
            integration_pending=['Actual state/settings/monitor/reset algorithm; real OVP/bypass guardian, stock-policy completeness, class lifetime and combined physical-provider validation remain gates.'])
    missing = {}
    return specs, missing


def support_plan(src):
    d = src / 'kernel_device_modules-6.12/drivers'
    return {
        'rs4_tee_sched': dict(sources=[d / 'tee/gud/rs4_tee_sched.c'], reference_only=True),
        'adapter_class': dict(sources=[d / 'power/supply/adapter_class.c'],
            headers=[d / 'power/supply/adapter_class.h'],
            integration_pending=['Operation draining is compile-only; do not silently substitute the baseline runtime provider.']),
        'tran_fastcharge_voltage': dict(sources=[d / 'power/supply/tran_fastcharge_voltage.c'],
            headers=[d / 'power/supply' / n for n in ('tran_fastcharge_voltage.h', 'charger_class.h', 'charger_transsion.h')],
            providers=['charger_class.ko']),
        'mtk_charger_algorithm_class': dict(sources=[d / 'power/supply/mtk_charger_algorithm_class.c'],
            headers=[d / 'power/supply/mtk_charger_algorithm_class.h'],
            integration_pending=['Private callback SRCU lifetime fix; runtime removal/fault evidence required, no silent BSP replacement.']),
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('label')
    parser.add_argument('--lab', type=Path, default=os.environ.get('LAB'))
    parser.add_argument('--workers', type=int, default=2)
    parser.add_argument('--jobs', type=int, default=2)
    parser.add_argument('--gendwarfksyms', type=Path)
    args = parser.parse_args()
    if not args.lab or not re.fullmatch(r'[A-Za-z0-9_+-]+', args.label):
        parser.error('new simple label and --lab or LAB required')
    if args.workers < 1 or args.jobs < 1:
        parser.error('workers and jobs must be positive')
    lab = args.lab.resolve(strict=True)
    src = Path(__file__).resolve().parents[1]
    specs, missing = plan(src)
    layers = build_layers(specs)
    root = lab / 'work' / args.label
    root.mkdir()
    generated = root / 'generated'
    generated.mkdir()
    table = generated / 'tran_aging_stock_table.h'
    table_metadata = runpy.run_path(str(src / 'x6833b/extract-aging-table.py'))['extract'](
        lab / 'refs/ofox_tree_X6833B/recovery/root/lib/modules/tran_battery_aging.ko', table)
    specs['tran_battery_aging.ko']['headers'].append(table)
    backlog = re.findall(r'^\* ``([^`]+\.ko)``:', (src / 'x6833b/REMAINING-PORTS.rst').read_text(), re.M)
    assert len(backlog) == 17 and set(backlog) == set(specs) | set(missing)
    kernel = lab / 'work/x6833b-v3b/bsp'
    baseline = {n: sha(kernel / n) for n in ('kernel.config', 'vmlinux.symvers', 'Image.gz')}
    env = dict(os.environ, PYTHONDONTWRITEBYTECODE='1')
    if args.gendwarfksyms:
        generator = args.gendwarfksyms.resolve(strict=True)
        if not re.fullmatch(r'[A-Za-z0-9_./+-]+', str(generator)):
            parser.error('generator path must be Kbuild safe')
    rows = {n: {'stock_module': n, 'status': 'missing-implementation', 'reason': reason,
                'stock_equivalence_verified': False, 'phone_staged': False}
            for n, reason in missing.items()}
    argv = [sys.executable, str(src / 'x6833b/build-recovery-local.py'),
            str(lab / 'work/local-ddk/kernel'), str(kernel)]
    if args.gendwarfksyms:
        argv += ['--gendwarfksyms', str(generator)]
    support_results = {}

    def build(item):
        name, spec = item
        output = root / name.removesuffix('.ko')
        command = [*argv, str(output), *map(str, spec['sources']), '--jobs', str(args.jobs),
            '--llvm-bin', str(lab / 'work/kleaf/prebuilts/clang/host/linux-x86/clang-r536225/bin'),
            '--build-tools', str(lab / 'work/kleaf/prebuilts/kernel-build-tools/linux-x86')]
        if spec.get('module_name'):
            command += ['--module-name', spec['module_name']]
        if spec.get('headers'):
            command += ['--headers', *map(str, spec['headers'])]
        for inc in spec.get('includes', []):
            command += ['--include-dir', str(inc)]
        for provider in spec.get('providers', []):
            command += ['--provider', str(kernel / 'modules' / provider)]
        for provider in spec.get('support_providers', []):
            command += ['--provider', str(root / ('support-' + provider) / (provider + '.ko'))]
        dependencies = candidate_dependencies(specs, name) if name in specs else set()
        for provider in sorted(dependencies):
            dependency = specs[provider]
            target = dependency.get('module_name', dependency['sources'][0].stem)
            command += ['--provider', str(root / provider.removesuffix('.ko') / (target + '.ko'))]
        source_hashes = {str(p.relative_to(src)) if p.is_relative_to(src) else 'generated/' + p.name: sha(p)
                         for p in [*spec['sources'], *spec.get('headers', []), *spec.get('forced_headers', [])]}
        local_env = dict(env)
        if spec.get('forced_headers'):
            # Select the actual vendor SiP header before the upstream header
            # sharing its include guard; never invent/disable a secure call.
            paths = spec['forced_headers']
            if any(not re.fullmatch(r'[A-Za-z0-9_./+-]+', str(p)) for p in paths):
                raise ValueError('forced header paths must be Kbuild safe')
            local_env['KCFLAGS'] = local_env.get('KCFLAGS', '') + ''.join(' -include ' + str(p) for p in paths)
        proc = subprocess.run(command, env=local_env, capture_output=True, text=True)
        log = root / (name + '.build.log')
        log.write_text(proc.stdout + proc.stderr)
        errors = re.findall(r'^.*(?:error:|ERROR:|ValueError:|undefined!).*$',
                            proc.stdout + proc.stderr, re.M)
        result = {'stock_module': name, 'status': 'built' if proc.returncode == 0 else 'build-failed',
                  'returncode': proc.returncode, 'source_sha256': source_hashes,
                  'command': command, 'log': str(log.relative_to(lab)), 'log_sha256': sha(log),
                  'kcflags': local_env.get('KCFLAGS', ''),
                  'errors': errors[:30], 'reference_only': spec.get('reference_only', False),
                  'integration_pending': spec.get('integration_pending', []),
                  'runtime_support_candidates': spec.get('runtime_support_candidates', []),
                  'candidate_dependencies': sorted(dependencies),
                  'stock_equivalence_verified': False, 'phone_staged': False}
        if output.is_dir():
            result['produced_modules'] = {p.name: sha(p) for p in output.glob('*.ko')}
        if proc.returncode == 0:
            result['build'] = json.loads((output / 'build.json').read_text())
        print(name + ': ' + result['status'], flush=True)
        return name, result

    with ThreadPoolExecutor(max_workers=args.workers) as pool:
        for name, result in pool.map(build, [('support-' + n, s) for n, s in sorted(support_plan(src).items())]):
            support_results[name] = result
        for layer in layers:
            ready = []
            for name in layer:
                failed = sorted(dep for dep in candidate_dependencies(specs, name)
                                if rows[dep]['status'] != 'built')
                failed += sorted('support-' + dep for dep in specs[name].get('support_providers', [])
                                 if support_results['support-' + dep]['status'] != 'built')
                if failed:
                    rows[name] = {'stock_module': name, 'status': 'dependency-failed',
                                  'reason': 'Failed dependencies: ' + ', '.join(failed),
                                  'stock_equivalence_verified': False, 'phone_staged': False}
                    print(name + ': dependency-failed', flush=True)
                else:
                    ready.append((name, specs[name]))
            for name, result in pool.map(build, ready):
                rows[name] = result
    assert baseline == {n: sha(kernel / n) for n in baseline}
    result = {'purpose': 'Build-first inventory of all 17 stock rows. No runtime tests, loading, staging, firmware or flash.',
              'stock_rows': 17, 'modules': {n: rows[n] for n in backlog},
              'support_builds': support_results,
              'generated_numerical_table': table_metadata,
              'built': sum(r['status'] == 'built' for r in rows.values()),
               'build_failed': sum(r['status'] == 'build-failed' for r in rows.values()),
               'dependency_failed': sum(r['status'] == 'dependency-failed' for r in rows.values()),
              'support_build_failed': sum(r['status'] == 'build-failed' for r in support_results.values()),
              'missing_implementation': len(missing), 'baseline_sha256': baseline,
              'runtime_tests_started': False, 'flash_package_created': False,
              'gendwarfksyms_sha256': sha(generator) if args.gendwarfksyms else None}
    result['gendwarfksyms_mode'] = 'stable' if args.gendwarfksyms else 'kbuild-default'
    (root / 'result.json').write_text(json.dumps(result, indent=2) + '\n')
    print(json.dumps({k: result[k] for k in ('stock_rows', 'built', 'build_failed', 'missing_implementation')}, indent=2))
    return 0 if result['built'] == 17 and not result['support_build_failed'] else 1


if __name__ == '__main__':
    raise SystemExit(main())
