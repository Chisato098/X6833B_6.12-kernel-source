#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Build guarded remaining17 RAM fixtures and actual experimental MMC bridge.

Requires a successful matching batch. No loading, physical DT, staging or flash.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
import os
from pathlib import Path
import runpy
import subprocess
import sys


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('batch', type=Path)
    parser.add_argument('--lab', type=Path, default=os.environ.get('LAB'))
    args = parser.parse_args()
    if not args.lab:
        parser.error('LAB is required')
    lab = args.lab.resolve(strict=True)
    src = Path(__file__).resolve().parents[2]
    sys.path.insert(0, str(src / 'x6833b'))
    batch = args.batch.resolve(strict=True)
    receipt = json.loads((batch / 'result.json').read_text())
    if receipt['built'] != 17 or receipt['support_build_failed']:
        raise ValueError('all 17 and their support builds must succeed first')
    for row in [*receipt['modules'].values(), *receipt['support_builds'].values()]:
        if row['status'] != 'built':
            raise ValueError('unbuilt row')
        for name, digest in row['produced_modules'].items():
            if sha(batch / row['stock_module'].removesuffix('.ko') / name) != digest:
                raise ValueError('modified batch artifact: ' + name)
    output = args.output.resolve()
    output.mkdir()
    power = src / 'kernel_device_modules-6.12/drivers/power/supply'
    mmc = src / 'kernel_device_modules-6.12/drivers/mmc/host'
    vendor = src / 'kernel_device_modules-6.12'
    tests = Path(__file__).parent
    common = [sys.executable, str(src / 'x6833b/build-recovery-local.py'),
        str(lab / 'work/local-ddk/kernel'), str(lab / 'work/x6833b-v3b/bsp')]
    flags = ['--jobs', '2', '--llvm-bin', str(lab / 'work/kleaf/prebuilts/clang/host/linux-x86/clang-r536225/bin'),
        '--build-tools', str(lab / 'work/kleaf/prebuilts/kernel-build-tools/linux-x86'),
        '--gendwarfksyms', str(lab / 'work/matching-host-tools-v2/gendwarfksyms')]
    plans = {
        'autok': {'sources': [tests / 'remaining17-autok-test.c'], 'headers': [mmc / 'mtk-mmc-autok.h'],
                  'providers': [batch / 'mtk-mmc-autok/mtk-mmc-autok.ko']},
        'classes': {'sources': [tests / 'remaining17-class-test.c'],
            'headers': [power / n for n in ('adapter_class.h', 'mtk_charger_algorithm_class.h', 'tran_otg.h', 'tran_usb_owner.h')],
            'providers': [batch / n / (n + '.ko') for n in ('usb_switch', 'tran_otg', 'tran_chg', 'tran_battery_aging', 'rfc_ta')],
            'overrides': [batch / ('support-' + n) / (n + '.ko') for n in ('adapter_class', 'mtk_charger_algorithm_class')]},
        'mmc-provider': {'sources': [mmc / 'mtk-mmc.c'],
            'headers': [mmc / n for n in ('mtk-mmc-autok.h', 'mtk-mmc-autok-provider.h', 'mtk-mmc.h', 'mtk-mmc-dbg.h')],
            'includes': [mmc, src / 'drivers/mmc/host', vendor / 'include',
                vendor / 'drivers/misc/mediatek/include', vendor / 'drivers/char/rpmb',
                vendor / 'drivers/misc/transsion/sd_tray'],
            'providers': [batch / 'mtk-mmc-autok/mtk-mmc-autok.ko', *[lab / 'work/x6833b-v3b/bsp/modules' / n for n in (
                'sd_tray.ko', 'cqhci.ko', 'mtk-mmc-dbg.ko', 'blocktag.ko', 'mtk-dvfsrc.ko', 'pinctrl-mtk-common-v2_debug.ko')]],
            'kcflags': '-DX6833B_AUTOK_CANDIDATE -DTRANSSION_SD_TRAY -DCONFIG_DEVICE_MODULES_MMC_DEBUG=1'},
    }

    def build(item):
        name, spec = item
        command = [*common, str(output / name), *map(str, spec['sources']), *flags, '--headers', *map(str, spec['headers'])]
        for flag, key in (('--provider', 'providers'), ('--provider-override', 'overrides'), ('--include-dir', 'includes')):
            for path in spec.get(key, []):
                command.extend([flag, str(path)])
        env = dict(os.environ, KCFLAGS=spec.get('kcflags', ''), PYTHONDONTWRITEBYTECODE='1')
        proc = subprocess.run(command, env=env, capture_output=True, text=True)
        log = output / (name + '.log')
        log.write_text(proc.stdout + proc.stderr)
        result = {'returncode': proc.returncode, 'command': command, 'kcflags': env['KCFLAGS'],
                  'log_sha256': sha(log), 'source_sha256': {str(p.relative_to(src)): sha(p) for p in [*spec['sources'], *spec['headers']]}}
        print(f'{name}: result={proc.returncode}\n' + (proc.stdout + proc.stderr)[-2500:], flush=True)
        return name, result

    with ThreadPoolExecutor(max_workers=2) as pool:
        results = dict(pool.map(build, plans.items()))
    failed = any(r['returncode'] for r in results.values())
    (output / 'result.json').write_text(json.dumps({'result': int(failed), 'builds': results,
        'batch_result_sha256': sha(batch / 'result.json'),
        'external_source_sha256': {'kernel_device_modules-6.12/drivers/misc/mediatek/include/mt-plat/dvfsrc-exp.h':
            sha(vendor / 'drivers/misc/mediatek/include/mt-plat/dvfsrc-exp.h')},
        'physical_validation': False, 'phone_staged': False}, indent=2) + '\n')
    return int(failed)


if __name__ == '__main__':
    raise SystemExit(main())
