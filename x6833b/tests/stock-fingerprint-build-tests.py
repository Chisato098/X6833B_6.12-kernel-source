#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Build the un-staged V908 fingerprint candidate, guarded RAM fixture and client.

This only compiles. It neither exercises sensors/TEE nor changes a phone stage.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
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
    tests = Path(__file__).parent
    fp = src / 'kernel_device_modules-6.12/drivers/input/fingerprint/tran_stock'
    display = src / 'kernel_device_modules-6.12/drivers/gpu/drm/mediatek/mediatek_v2/mtk_disp_notify.h'
    output = args.output.resolve()
    output.mkdir()
    common = [sys.executable, str(src / 'x6833b/build-recovery-local.py'),
              str(lab / 'work/local-ddk/kernel'), str(lab / 'work/x6833b-v3b/bsp')]
    flags = ['--jobs', '2', '--llvm-bin', str(lab / 'work/kleaf/prebuilts/clang/host/linux-x86/clang-r536225/bin'),
             '--build-tools', str(lab / 'work/kleaf/prebuilts/kernel-build-tools/linux-x86'),
             '--gendwarfksyms', str(lab / 'work/matching-host-tools-v2/gendwarfksyms'),
             '--provider', str(lab / 'work/x6833b-v3b/bsp/modules/mtk_disp_notify.ko')]
    plans = {
        'candidate': ([*common, str(output / 'candidate'), str(fp / 'tran_fp.c'), *flags,
                       '--headers', *map(str, [*sorted(fp.glob('*.h')), display])],
                      [fp / 'tran_fp.c', *sorted(fp.glob('*.h')), display]),
        'fixture': ([*common, str(output / 'fixture'), str(tests / 'stock-fingerprint-fixture.c'),
                    *flags, '--headers', str(display)], [tests / 'stock-fingerprint-fixture.c', display]),
        'client': (['aarch64-linux-gnu-gcc', '-static', '-O2', '-Wall', '-Wextra', '-Werror',
                   '-I' + str(fp), str(tests / 'stock-fingerprint-io.c'), '-o', str(output / 'stock-fingerprint-io')],
                   [tests / 'stock-fingerprint-io.c', fp / 'tran_fp_ioctl.h']),
    }

    def build(item):
        name, (command, sources) = item
        proc = subprocess.run(command, env=dict(os.environ, PYTHONDONTWRITEBYTECODE='1'),
                              capture_output=True, text=True)
        log = output / (name + '.log')
        log.write_text(proc.stdout + proc.stderr)
        result = {'returncode': proc.returncode, 'command': command, 'log_sha256': sha(log),
                  'source_sha256': {str(p.relative_to(src)): sha(p) for p in sources}}
        print(f'{name}: result={proc.returncode}\n' + (proc.stdout + proc.stderr)[-2000:], flush=True)
        return name, result

    with ThreadPoolExecutor(max_workers=2) as pool:
        results = dict(pool.map(build, plans.items()))
    failed = any(row['returncode'] for row in results.values())
    result = {'result': int(failed), 'builds': results, 'physical_validation': False, 'phone_staged': False}
    if not results['client']['returncode']:
        client = {'source_sha256': results['client']['source_sha256'],
                  'client_sha256': sha(output / 'stock-fingerprint-io'), 'command': plans['client'][0]}
        (output / 'client-build.json').write_text(json.dumps(client, indent=2) + '\n')
    (output / 'result.json').write_text(json.dumps(result, indent=2) + '\n')
    return int(failed)


if __name__ == '__main__':
    raise SystemExit(main())
