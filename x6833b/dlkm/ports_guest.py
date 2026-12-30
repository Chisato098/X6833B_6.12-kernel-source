#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Exercise a selected vendor_dlkm port on the exact TEST11 provider closure."""
import argparse
import json
from pathlib import Path
import re

from build import digest
import guest
from pair import IMAGE_SHA, SYM_SHA, require
import ports
from test9_stage import ANDROID, REPORT, check_versions, norm, read_symvers

STAGE = '2044da13bcf9bafff3836d3ad7dcfcbc6b90ed9e0d9564ea4351fa526a099e8b'
DRM = '85e29cc0a61c3af264bef3bc547a87d417de221c90c759f40680f335e741b5d3'
FPS_SYSFS = '''
f=/sys/kernel/fpsgo/xgf/xgf_ema_dividend
test "$(cat "$f")" = 5
for n in 1 9 5; do
    echo "$n" >"$f"
    test "$(cat "$f")" = "$n"
done
echo 10 >"$f"
test "$(cat "$f")" = 5
test "$(cat /sys/kernel/fpsgo/xgf/xgf_dep_frames)" = 10
test "$(cat /sys/kernel/fpsgo/fstb/margin_mode)" = 2
echo FPS-SYSFS:OK
'''

FPS_TEST = '''
cd /lib/modules
for pass in 1 2 3; do
    insmod fps_test.ko detached=1
    rmmod fps_test
    insmod fpsgo.ko
    sha256sum /sys/kernel/btf/fpsgo
    insmod fps_test.ko
    rmmod fps_test
    rmmod fpsgo
    test ! -e /sys/module/fpsgo
done
insmod fps_test.ko detached=1
rmmod fps_test
echo FPS-LIFETIME:OK
'''


def check_frames(text, btf):
    rows = re.findall(r'FPS-CHECK:(live|absent) (\d+)', text)
    require(len(rows) == 7 and rows[0] == ('absent', '6') and
            all(row == rows[i % 2] for i, row in enumerate(rows)) and
            rows[1][0] == 'live' and int(rows[1][1]) >= 90 and
            text.count(btf + '  /sys/kernel/btf/fpsgo\n') == 3 and
            'FPS-LIFETIME:OK\n' in text and 'FPS-FAIL:' not in text,
            'missing frame checks or incomplete teardown')
    print('FPSGO frame and cadence checks per cycle:', rows[1][1])


def closure(stage, drm, bundle, trial, board, roots):
    require(digest(stage / 'stages.json') == STAGE and digest(drm) == DRM, 'expected TEST11 and TEST2')
    manifest = json.loads((stage / 'stages.json').read_text())
    paths = {}
    for part in ('vendor_boot', 'vendor_dlkm'):
        for name in manifest[part]:
            rel = part + '/lib/modules/' + name
            require(digest(stage / rel) == manifest['sha256'][rel], 'modified dependency ' + name)
            paths[name] = stage / rel
    paths['mediatek-drm.ko'] = drm
    for name, expected in board['modules'].items():
        require(digest(trial / name) == expected, 'modified build: ' + name)
        paths[name] = trial / name
    mods = {norm(n): REPORT['read_module'](p) for n, p in paths.items()}
    require(len(mods) == len(paths), 'duplicate module')
    needed = ANDROID['ordered'](mods, roots)
    # Use the actual stage order and reject any provider that would be late.
    keys = [k for k in mods if k in needed]
    require(ANDROID['ordered'](mods, keys) == keys, 'invalid load order')
    count, errors = check_versions([mods[k] for k in keys], read_symvers(bundle / 'vmlinux.symvers'))
    require(not errors, 'provider mismatch: ' + str(errors[:3]))
    return {'lib/modules/' + mods[k].path.name: mods[k].path for k in keys}, count


def execute(pair, bundle, stage, drm, trial, fixture, busybox, log):
    board = json.loads((trial / 'build.json').read_text())
    mode = board['ports']
    require(board['image'] == digest(pair / 'Image') == IMAGE_SHA and
            board['kernel_symvers'] == digest(bundle / 'vmlinux.symvers') == SYM_SHA and
            board['contract'] == ports.verify(bundle, trial, mode), 'wrong target or port')
    roots = {'fps-base': ['mtk_fpsgo_v3'], 'fps': ['fpsgo'], 'fps-test': ['fpsgo', 'fps_test']}
    require(mode in roots, 'unrecognized test')
    files, versions = closure(stage, drm, bundle, trial, board, roots[mode])
    manual = {'fpsgo.ko', 'fps_test.ko'} if mode == 'fps-test' else set()
    script = 'set -eu\n' + ''.join('insmod /' + path + '\n' for path in files if Path(path).name not in manual)
    script += 'sha256sum /sys/kernel/btf/mtk_fpsgo_v3\n' + FPS_SYSFS
    if mode == 'fps-test':
        script += FPS_TEST
    if mode == 'fps':
        script += 'sha256sum /sys/kernel/btf/fpsgo\n'
    text = guest.run(pair / 'Image', fixture / 'lab.dtb', busybox, script, files, log,
                     registers=fixture / 'sram.bin', firmware=pair / 'tfa.bin', timeout=300)
    require(text.count('FPS-SYSFS:OK\n') == 1 and
            board['split_btf'][ports.CORE] + '  /sys/kernel/btf/mtk_fpsgo_v3\n' in text,
            'missing sysfs or live BTF result')
    if mode == 'fps-test':
        check_frames(text, board['split_btf']['fpsgo.ko'])
    if mode == 'fps':
        require(board['split_btf']['fpsgo.ko'] + '  /sys/kernel/btf/fpsgo\n' in text, 'wrong FPSGO')
    print(f'{mode}: {len(files)} modules, {versions} symbol versions, live BTF and sysfs passed')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('pair', 'bundle', 'stage', 'drm', 'trial', 'fixture', 'busybox', 'log'):
        parser.add_argument(name, type=Path)
    execute(**vars(parser.parse_args()))
