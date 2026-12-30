#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Build actual main charger and guarded actual-interface/RAM OVP tests, no stage."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--lab', type=Path, default=os.environ.get('LAB'))
    args = parser.parse_args()
    if not args.lab:
        parser.error('LAB is required')
    lab = args.lab.resolve(strict=True)
    src = Path(__file__).resolve().parents[2]
    vendor = src / 'kernel_device_modules-6.12'
    power = vendor / 'drivers/power/supply'
    tests = Path(__file__).parent
    output = args.output.resolve()
    output.mkdir()
    providers = lab / 'work/x6833b-v3b/bsp/modules'
    common = [sys.executable, str(src / 'x6833b/build-recovery-local.py'),
              str(lab / 'work/local-ddk/kernel'), str(providers.parent)]
    flags = ['--jobs', '2', '--llvm-bin', str(lab / 'work/kleaf/prebuilts/clang/host/linux-x86/clang-r536225/bin'),
             '--build-tools', str(lab / 'work/kleaf/prebuilts/kernel-build-tools/linux-x86'),
             '--gendwarfksyms', str(lab / 'work/matching-host-tools-v2/gendwarfksyms')]
    for path in (vendor / 'include', vendor / 'drivers/misc/mediatek/include',
                 vendor / 'drivers/misc/mediatek/power_throttling', vendor / 'drivers/misc/mediatek/typec/tcpc/inc',
                 vendor / 'drivers/misc/mediatek/usb/usb20', power / 'ufcs'):
        flags += ['--include-dir', str(path)]
    framework_sources = [power / n for n in ('mtk_adapter_switch.c', 'mtk_basic_charger.c',
        'mtk_charger.c', 'mtk_charger_intf.c', 'mtk_pulse_charger.c')]
    plans = {
        'framework': (framework_sources, 'mtk_charger_framework', [providers / n for n in (
            'charger_class.ko', 'adapter_class.ko', 'mtk_battery_manager.ko', 'mtk_charger_algorithm_class.ko')]),
        'fixture': ([tests / 'remaining17-ovp-test.c', power / 'mtk_charger_intf.c'], 'remaining17-ovp-fixture',
                    [output / 'framework/mtk_charger_framework.ko', *[providers / n for n in (
                        'charger_class.ko', 'adapter_class.ko', 'mtk_battery_manager.ko', 'mtk_charger_algorithm_class.ko')]]),
    }
    results = {}
    for name, (sources, module, roots) in plans.items():
        headers = sorted(power.glob('*.h'))
        command = [*common, str(output / name), *map(str, sources), *flags, '--module-name', module,
                   '--headers', *map(str, headers)]
        for path in roots:
            # Only this disposable fixture selects the ABI-identical framework
            # candidate. Ordinary provider ambiguity refusal remains unchanged.
            flag = '--provider-override' if path == output / 'framework/mtk_charger_framework.ko' else '--provider'
            command += [flag, str(path)]
        proc = subprocess.run(command, env=dict(os.environ, PYTHONDONTWRITEBYTECODE='1'),
                              capture_output=True, text=True)
        log = output / (name + '.log')
        log.write_text(proc.stdout + proc.stderr)
        results[name] = {'returncode': proc.returncode, 'command': command, 'log_sha256': sha(log),
                         'source_sha256': {str(p.relative_to(src)): sha(p) for p in [*sources, *headers]}}
        print(f'{name}: result={proc.returncode}\n' + (proc.stdout + proc.stderr)[-2500:], flush=True)
        if proc.returncode:
            break
    failed = len(results) != 2 or any(row['returncode'] for row in results.values())
    (output / 'result.json').write_text(json.dumps({'result': int(failed), 'builds': results,
        'physical_validation': False, 'guardian_implemented': False, 'phone_staged': False}, indent=2) + '\n')
    return int(failed)


if __name__ == '__main__':
    raise SystemExit(main())
