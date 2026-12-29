#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Actual fair.ko, restricted wakeup hook and user threads in diskless QEMU."""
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
    parser.add_argument('candidate', type=Path)
    parser.add_argument('probe', type=Path)
    parser.add_argument('client', type=Path)
    parser.add_argument('--lab', type=Path, default=os.environ.get('LAB'))
    args = parser.parse_args()
    if not args.lab or not re.fullmatch(r'[A-Za-z0-9_+-]+', args.label):
        parser.error('a new simple label and --lab or LAB are required')
    lab = args.lab.resolve(strict=True)
    src = Path(__file__).resolve().parents[2]
    driver = src / 'kernel_device_modules-6.12/drivers/misc/transsion/tran_sched'
    candidate, probe, client = (p.resolve(strict=True) for p in
                                (args.candidate, args.probe, args.client))
    build = json.loads(candidate.with_name('build.json').read_text())
    assert build['module_sha256']['fair.ko'] == sha(candidate)
    for name, digest in build['source_sha256'].items():
        assert sha(driver / name) == digest
    pb = json.loads(probe.with_name('build.json').read_text())
    assert pb['module_sha256'][probe.name] == sha(probe)
    assert pb['provider_sha256']['fair.ko'] == sha(candidate)
    assert pb['source_sha256']['tran-sched-probe.c'] == sha(Path(__file__).with_name('tran-sched-probe.c'))
    paths = [*driver.glob('*.c'), *driver.glob('*.h'),
             *Path(__file__).parent.glob('tran-sched-*')]
    hashes = {str(p.relative_to(src)): sha(p) for p in paths}
    root = lab / 'work' / args.label
    root.mkdir()
    qemu = shutil.which('qemu-system-aarch64')
    # Generate an actual eight-CPU virt DT. Retain this kernel's established
    # compatibility list, without installing any MT6789 hardware nodes.
    base = root / 'virt8.dtb'
    subprocess.run([qemu, '-machine', f'virt,gic-version=3,dumpdtb={base}', '-cpu', 'max',
                    '-smp', '8', '-m', '1024', '-display', 'none', '-nodefaults'], check=True,
                   stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    compat = subprocess.check_output(['fdtget', '-t', 's', lab / 'work/vm/virt-compat.dtb', '/', 'compatible'],
                                     text=True).strip().split()
    subprocess.run(['fdtput', '-t', 's', base, '/', 'compatible', *compat], check=True)
    subprocess.run(['fdtput', '-t', 's', base, '/', 'model', 'linux,dummy-virt'], check=True)
    subprocess.run(['fdtput', '-p', '-c', base, '/tran-sched-fixture'], check=True)
    bindir = root / 'bin'
    bindir.mkdir()
    wrapper = bindir / 'qemu-system-aarch64'
    wrapper.write_text('#!/bin/bash\nset -eu\nargs=()\nwhile (( $# )); do\n'
                       ' case "$1" in -smp) shift; args+=(-smp 8);; *) args+=("$1");; esac\n'
                       ' shift\ndone\nexec ' + qemu + ' "${args[@]}"\n')
    wrapper.chmod(0o700)

    def run(repeat):
        tag = args.label + '-' + str(repeat)
        proc = subprocess.run([sys.executable, str(lab / 'work/vm/run.py'),
            str(Path(__file__).with_name('tran-sched-test.sh')), tag,
            '--kernel', str(lab / 'work/x6833b-v3b/Image'), '--board-loop', '--timeout', '150',
            '--input', 'fair.ko', str(candidate), '--input', probe.name, str(probe),
            '--input', 'tran-sched-io', str(client)],
            env=dict(os.environ, SRC=str(src), LAB=str(lab), VM_DTB=str(base),
                     PATH=str(bindir) + os.pathsep + os.environ['PATH']),
            capture_output=True, text=True)
        (root / f'host-{repeat}.txt').write_text(proc.stdout + proc.stderr)
        log = lab / 'logs' / (tag + '.log')
        text = log.read_text()
        assert proc.returncode == 0, (proc.stdout[-12000:], proc.stderr[-2000:])
        assert not re.search(r'Kernel panic|\bBUG:|Oops:|WARNING: CPU|Unknown symbol|'
                             r'Protected symbol|disagrees about version| FAIL ', text)
        for marker in ('DRIVERS result=0', 'TEST-END', 'X6833B-QEMU done'):
            assert text.splitlines().count(marker) == 1, marker
        count = re.findall(r'^TRAN-SCHED client cases=(\d+) result=0$', text, re.M)
        assert len(count) == 1 and int(count[0]) >= 100
        return {'result': 0, 'checks': int(count[0]), 'log': str(log.relative_to(lab)), 'log_sha256': sha(log)}

    # Each boot uses a fresh kernel: genuine restricted hooks cannot be unloaded.
    with ThreadPoolExecutor(max_workers=2) as pool:
        results = list(pool.map(run, (1, 2, 3)))
    assert hashes == {str(p.relative_to(src)): sha(p) for p in paths}
    (root / 'result.json').write_text(json.dumps({
        'purpose': 'Actual 6.12 fair module/proc/scheduler/affinity and restricted hook in QEMU; NOT phone validation.',
        'source_sha256': hashes, 'candidate_sha256': sha(candidate), 'probe_sha256': sha(probe),
        'client_sha256': sha(client), 'kernel_sha256': sha(lab / 'work/x6833b-v3b/Image'),
        'dtb_sha256': sha(base), 'results': results, 'result': 0, 'physical_validation': False,
    }, indent=2) + '\n')
    print('Actual fair.ko scheduler/proc/hook tests passed in three fresh eight-CPU QEMU boots.')


if __name__ == '__main__':
    main()
