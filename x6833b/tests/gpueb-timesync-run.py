#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Run actual GPUEB timesync lifetime tests in a marked diskless QEMU guest."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('label')
    parser.add_argument('fixture', type=Path)
    parser.add_argument('--lab', type=Path, default=os.environ.get('LAB'))
    args = parser.parse_args()
    if not args.lab or not re.fullmatch(r'[A-Za-z0-9_+-]+', args.label):
        parser.error('--lab (or LAB) and a new simple label are required')
    lab = args.lab.resolve(strict=True)
    src = Path(__file__).resolve().parents[2]
    driver = src / 'kernel_device_modules-6.12/drivers/gpu/mediatek/gpueb'
    fixture = args.fixture.resolve(strict=True)
    build = json.loads(fixture.with_name('build.json').read_text())
    provider = lab / 'work/x6833b-v3b/bsp/modules/mtk-mbox.ko'
    assert build['provider_sha256']['mtk-mbox.ko'] == sha(provider)
    paths = [driver / 'gpueb_timesync.c', driver / 'include/gpueb_timesync.h',
             driver / 'include/gpueb_ipi.h', driver / 'include/gpueb_common.h',
             driver / 'include/gpueb_helper.h', driver / 'include/ghpm_wrapper.h',
             src / 'kernel_device_modules-6.12/include/linux/soc/mediatek/mtk-mbox.h',
             src / 'kernel_device_modules-6.12/drivers/soc/mediatek/mtk-mbox.c']
    snapshots = [Path(name) for name in build['include_directories']]
    for path in paths[:6]:
        snapshot = next(folder / path.name for folder in snapshots if (folder / path.name).is_file())
        assert sha(snapshot) == sha(path), path
    paths += list(Path(__file__).parent.glob('gpueb-timesync-*'))
    hashes = {str(path.relative_to(src)): sha(path) for path in paths}
    assert build['module_sha256'][fixture.name] == sha(fixture)
    for name, digest in build['source_sha256'].items():
        assert sha(Path(__file__).with_name(name)) == digest
    root = lab / 'work' / args.label
    root.mkdir()

    def run(guard):
        phase = 'guard' if guard else 'ram'
        dtb = root / (phase + '.dtb')
        shutil.copyfile(lab / 'work/vm/virt-compat.dtb', dtb)
        if not guard:
            subprocess.run(['fdtput', '-p', '-c', dtb, '/gpueb-timesync-fixture'], check=True)
        script = Path(__file__).with_name('gpueb-timesync-' + ('guard-test.sh' if guard else 'test.sh'))
        tag = args.label + '-' + phase
        proc = subprocess.run([
            sys.executable, str(lab / 'work/vm/run.py'), str(script), tag,
            '--kernel', str(lab / 'work/x6833b-v3b/Image'), '--board-loop', '--timeout', '120',
            '--input', fixture.name, str(fixture),
            '--input', provider.name, str(provider),
        ], env=dict(os.environ, SRC=str(src), LAB=str(lab), VM_DTB=str(dtb)),
            capture_output=True, text=True)
        (root / (phase + '-host.txt')).write_text(proc.stdout + proc.stderr)
        log = lab / 'logs' / (tag + '.log')
        text = log.read_text()
        assert proc.returncode == 0, (proc.stdout[-8000:], proc.stderr[-2000:])
        for marker in ('DRIVERS result=0', 'TEST-END', 'X6833B-QEMU done'):
            assert text.splitlines().count(marker) == 1, marker
        assert not re.search(r'Kernel panic|\bBUG:|Oops:|WARNING: CPU|Unknown symbol|'
                             r'Protected symbol|disagrees about version| FAIL ', text)
        counts = []
        if guard:
            assert text.splitlines().count('GPUEB-TIMESYNC guard-refused=1') == 1
        else:
            for repeat in (1, 2, 3):
                found = re.findall(rf'^GPUEB-TIMESYNC pass={repeat} cases=(\d+)$', text, re.M)
                assert len(found) == 1 and int(found[0]) >= 80
                counts.append(int(found[0]))
        return phase, {'result': 0, 'cases_per_load': counts,
                       'raw_log': str(log.relative_to(lab)), 'raw_log_sha256': sha(log)}

    with ThreadPoolExecutor(max_workers=2) as pool:
        results = dict(pool.map(run, (False, True)))
    assert hashes == {str(path.relative_to(src)): sha(path) for path in paths}
    (root / 'result.json').write_text(json.dumps({
        'purpose': 'Actual GPUEB timesync and matching mailbox provider on RAM; layout/timers/work/suspend/resume/devres and byte-length copy contract, NO firmware or physical IPI validation.',
        'source_sha256': hashes, 'fixture_sha256': sha(fixture),
        'provider_sha256': sha(provider),
        'kernel_sha256': sha(lab / 'work/x6833b-v3b/Image'), 'results': results,
        'result': 0, 'complete_gpueb_module': False, 'physical_validation': False,
    }, indent=2) + '\n')
    print('GPUEB timesync: actual timer/work/devres tests x3 reloads and unmarked-DT guard passed.')


if __name__ == '__main__':
    main()
