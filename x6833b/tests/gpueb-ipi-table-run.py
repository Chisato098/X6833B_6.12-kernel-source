#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Diskless, marked QEMU tests of the actual GPUEB IPI table parser, no firmware."""
import argparse
from concurrent.futures import ThreadPoolExecutor
from copy import deepcopy
import errno
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def vectors():
    base = {'mbox-count': [2], 'mbox-size': [64], 'slot-size': [4], 'ts-mbox': [1],
            'send-table': [1, 1, 4, 0, 0, 6], 'recv-table': [0, 0, 2, 0, 1, 1, 1, 3, 1, 0],
            'send-name-table': ['SEND-1', 'SEND-0'], 'recv-name-table': ['RECV-0', 'RECV-1']}
    rows = []

    def case(label, error=0, changes=None, omit=(), fail=0, parallel=False, wrapper=False):
        properties = deepcopy(base)
        properties.update(changes or {})
        for key in omit:
            del properties[key]
        rows.append({'label': label, 'properties': properties, 'error': error,
                     'fail': fail, 'parallel': parallel, 'wrapper': wrapper})

    case('permuted', parallel=True)
    for key in base:
        case('missing-' + key, -errno.EINVAL, omit=(key,))
    for key in ('mbox-count', 'mbox-size', 'slot-size', 'ts-mbox'):
        case('extra-' + key, -errno.EINVAL, {key: base[key] + [0]})
    for value in (0, 17, 0xffffffff):
        case(f'mbox-count-{value}', -errno.EINVAL, {'mbox-count': [value]})
    for value in (0, (1 << 20) + 1, 0xffffffff):
        case(f'mbox-size-{value}', -errno.EINVAL, {'mbox-size': [value]})
    for value in (0, 1, 8, 0xffffffff):
        case(f'slot-size-{value}', -errno.EINVAL, {'slot-size': [value]})
    for value in (2, 16, 0xffffffff):
        case(f'ts-mbox-{value}', -errno.EINVAL, {'ts-mbox': [value]})
    for key, width in (('send-table', 3), ('recv-table', 5)):
        for tail in range(1, width):
            case(f'{key}-partial-{tail}', -errno.EINVAL, {key: base[key] + [0] * tail})
        case(key + '-empty', -errno.EINVAL, {key: []})
        case(key + '-unequal', -errno.EINVAL, {key: base[key][:width]})
        for index, values in ((0, (2, 31, 32, 0xffffffff)),
                              (1, (2, 16, 0xffffffff)), (2, (0, 65, 0xffffffff))):
            for value in values:
                cells = list(base[key])
                cells[index] = value
                case(f'{key}-field-{index}-{value}', -errno.EINVAL, {key: cells})
        cells = list(base[key])
        cells[0] = cells[width]
        case(key + '-duplicate-id', -errno.EINVAL, {key: cells})
        names = key.replace('table', 'name-table')
        case(names + '-missing', -errno.EINVAL, {names: ['one']})
        case(names + '-extra', -errno.EINVAL, {names: ['one', 'two', 'three']})
        case(names + '-empty', -errno.EINVAL, {names: ['', 'two']})
        case(names + '-duplicate', -errno.EINVAL, {names: ['same', 'same']})
    for index in (3, 4):
        for value in (2, 3, 4, 0xffffffff):
            cells = list(base['recv-table'])
            cells[index] = value
            case(f'recv-option-{index}-{value}', -errno.EINVAL, {'recv-table': cells})
    # Individually bounded messages must also fit their combined mailbox range.
    case('cross-direction-overflow', -errno.EINVAL, {'mbox-size': [6]})
    case('same-direction-overflow', -errno.EINVAL, {'send-table': [1, 0, 60, 0, 0, 6]})
    for count in (1, 16, 20, 21):
        props = {'mbox-count': [16], 'ts-mbox': [15], 'mbox-size': [256],
                 'send-table': [v for i in reversed(range(count)) for v in (i, i % 16, i + 1)],
                 'recv-table': [v for i in range(count) for v in (i, i % 16, i + 1, i % 2, (i+1) % 2)],
                 'send-name-table': [f'SEND-{i}' for i in reversed(range(count))],
                 'recv-name-table': [f'RECV-{i}' for i in range(count)]}
        case(f'channels-{count}', 0 if count <= 20 else -errno.EINVAL, props)
        if count == 20:
            # All three table allocations and all forty copied names must unwind.
            for fail in range(1, 44):
                case(f'allocation-{fail}', -errno.ENOMEM, props, fail=fail)
    case('last-representable-offset', changes={
        'mbox-count': [1], 'ts-mbox': [0], 'mbox-size': [1 << 20],
        'send-table': [0, 0, (1 << 20) - 1], 'recv-table': [0, 0, 1, 1, 1],
        'send-name-table': ['SEND'], 'recv-name-table': ['RECV']})
    case('good-after-failures', wrapper=True)
    return rows


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('label', help='new lab/work evidence directory name')
    parser.add_argument('fixture', type=Path)
    parser.add_argument('--lab', type=Path, default=os.environ.get('LAB'))
    args = parser.parse_args()
    if not args.lab or not re.fullmatch(r'[A-Za-z0-9_+-]+', args.label):
        parser.error('--lab (or LAB) and a simple new evidence label are required')
    lab = args.lab.resolve(strict=True)
    src = Path(__file__).resolve().parents[2]
    driver = src / 'kernel_device_modules-6.12/drivers/gpu/mediatek/gpueb'
    fixture = args.fixture.resolve(strict=True)
    build = json.loads(fixture.with_name('build.json').read_text())
    snapshots = [Path(name) for name in build['include_directories']]
    sources = [driver / 'gpueb_ipi.c', driver / 'include/gpueb_ipi.h',
               driver / 'include/gpueb_helper.h', driver / 'include/ghpm_wrapper.h',
               src / 'kernel_device_modules-6.12/include/linux/soc/mediatek/mtk-mbox.h',
               src / 'kernel_device_modules-6.12/include/linux/soc/mediatek/mtk_tinysys_ipi.h']
    sources += list(Path(__file__).parent.glob('gpueb-ipi-table-*'))
    hashes = {str(p.relative_to(src)): sha(p) for p in sources}
    assert build['module_sha256'][fixture.name] == sha(fixture)
    for name, digest in build['source_sha256'].items():
        assert sha(Path(__file__).with_name(name)) == digest
    for path in sources[:4]:
        snapshot = next(folder / path.name for folder in snapshots if (folder / path.name).is_file())
        assert sha(snapshot) == sha(path), path
    root = lab / 'work' / args.label
    root.mkdir()
    rows = vectors()
    (root / 'dt-cases.json').write_text(json.dumps(rows, indent=2) + '\n')

    def run(guard):
        phase = 'guard' if guard else 'ram'
        dtb = root / (phase + '.dtb')
        dts = subprocess.check_output(['dtc', '-q', '-I', 'dtb', '-O', 'dts',
                                      lab / 'work/vm/virt-compat.dtb'], text=True)
        if not guard:
            nodes = ['gpueb-ipi-table-fixture {']
            for index, row in enumerate(rows):
                nodes.append(f'case-{index} {{')
                for key, values in row['properties'].items():
                    if values and isinstance(values[0], str):
                        nodes.append(key + ' = ' + ', '.join(json.dumps(v) for v in values) + ';')
                    elif values:
                        nodes.append(key + ' = <' + ' '.join(hex(v) for v in values) + '>;')
                    else:
                        nodes.append(key + ';')
                nodes.append(f'test,expected-error = <{hex(row["error"] & 0xffffffff)}>;')
                if row['fail']:
                    nodes.append(f'test,fail-allocation = <{row["fail"]}>;')
                if row['parallel']:
                    nodes.append('test,parallel;')
                if row['wrapper']:
                    nodes.append('test,wrapper;')
                nodes.append('};')
            nodes.append('};')
            end = dts.rfind('};')
            dts = dts[:end] + '\n'.join(nodes) + '\n' + dts[end:]
        dts_path = dtb.with_suffix('.dts')
        dts_path.write_text(dts)
        subprocess.run(['dtc', '-q', '-I', 'dts', '-O', 'dtb', '-o', dtb, dts_path], check=True)
        script = Path(__file__).with_name('gpueb-ipi-table-' + ('guard-test.sh' if guard else 'test.sh'))
        tag = args.label + '-' + phase
        command = [sys.executable, str(lab / 'work/vm/run.py'), str(script), tag,
                   '--kernel', str(lab / 'work/x6833b-v3b/Image'), '--board-loop', '--timeout', '120',
                   '--input', fixture.name, str(fixture)]
        proc = subprocess.run(command, env=dict(os.environ, SRC=str(src), LAB=str(lab), VM_DTB=str(dtb)),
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
            assert text.splitlines().count('GPUEB-IPI-TABLE guard-refused=1') == 1
        else:
            for repeat in (1, 2, 3):
                found = re.findall(rf'^GPUEB-IPI-TABLE pass={repeat} cases=(\d+)$', text, re.M)
                assert len(found) == 1 and int(found[0]) >= 1000
                counts.append(int(found[0]))
        return phase, {'result': 0, 'cases_per_load': counts,
                       'raw_log': str(log.relative_to(lab)), 'raw_log_sha256': sha(log)}

    with ThreadPoolExecutor(max_workers=2) as pool:
        results = dict(pool.map(run, (False, True)))
    assert hashes == {str(p.relative_to(src)): sha(p) for p in sources}
    (root / 'result.json').write_text(json.dumps({
        'purpose': 'Actual GPUEB IPI parser/lookup/concurrent init and actual call wrapper with RAM-scripted send/power outcomes; NO mailbox/IRQ/firmware execution.',
        'source_sha256': hashes, 'fixture_sha256': sha(fixture), 'build_sha256': sha(fixture.with_name('build.json')),
        'kernel_sha256': sha(lab / 'work/x6833b-v3b/Image'), 'dt_cases': len(rows),
        'results': results, 'result': 0, 'complete_gpueb_module': False, 'physical_validation': False,
    }, indent=2) + '\n')
    print(f'GPUEB IPI table: {len(rows)} DT/fault cases x3 reloads and unmarked-DT guard passed.')


if __name__ == '__main__':
    main()
