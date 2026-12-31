#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Exercise a selected vendor_dlkm port with verified early display providers."""
import argparse
import json
from pathlib import Path
import re
import subprocess
import tempfile

import baseline
from build import digest
from display_image import DRM, RELEASES, TARGETS
import guest
from pair import IMAGE_SHA, SYM_SHA, require
import ports
from test9_stage import ANDROID, REPORT, check_versions, norm, read_symvers
from vcu_guest import clients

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

PNP_TEST = '''
cd /lib/modules
insmod pnpmgr.ko
sha256sum /sys/kernel/btf/pnpmgr
key=$(cat /sys/class/pnpmgr/pnpmgr/dev)
mknod /dev/pnpmgr c ${key%:*} ${key#*:}
test "$(find /sys/pnpmgr -type f | wc -l)" -eq 53
for bits in 32 64; do
    timeout 90 /client$bits
done
grep -q 'example 0 2 120-90 60-30' /sys/kernel/fpsgo/fstb/fstb_fps_list
f=/sys/pnpmgr/fpsgo_boost/fbt
if cat "$f/fre_db_cmd" >/dev/null 2>&1; then exit 12; fi
echo PNP-DETACHED:OK
'''

PNP_EXIT = '''
rmmod pnpmgr
test ! -e /sys/pnpmgr
test ! -e /sys/class/pnpmgr
insmod pnpmgr.ko
test "$(cat /sys/pnpmgr/ams/activity)" = default
test "$(cat /sys/pnpmgr/fpsgo_boost/boost_enable)" = 0
rmmod pnpmgr
echo PNP-RELOAD:OK
'''

FORECAST_TEST = '''
for pass in 1 2 3; do
    insmod tran_fre.ko
    sha256sum /sys/kernel/btf/tran_fre
    test "$(cat "$f/forecast_resuce_en")" = 0
    echo 1 >"$f/forecast_resuce_en"
    test "$(cat "$f/forecast_resuce_en")" = 1
    echo test.app,render,3,1 >"$f/forecast_resuce_list"
    grep -q 'test.app,render,3,1' "$f/forecast_resuce_list"
    echo 2,3,65,0 >"$f/fre_db_cmd"
    grep -q 'tout_percent:65' "$f/fre_db_cmd"
    echo 1,2,1,0 >"$f/fre_db_status"
    grep -q 'sample_cnt:0' "$f/fre_db_status"
    if test -e perf_test.ko; then
        insmod perf_test.ko
        rmmod perf_test
    fi
    echo 1,1,0,0 >"$f/fre_db_status"
    grep -q 'app_cb:7' "$f/fre_db_status"
    rmmod tran_fre
    test ! -e /sys/module/tran_fre
    if cat "$f/fre_db_cmd" >/dev/null 2>&1; then exit 13; fi
done
echo FRE-RELOAD:OK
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


def display_providers(drm):
    paths = {n: drm.with_name(n) for n in TARGETS}
    require(drm.name == DRM and all(not p.is_symlink() and p.is_file() for p in paths.values()) and
            {n: digest(p) for n, p in paths.items()} in RELEASES.values(), 'expected both display providers')
    return paths


def closure(stage, drm, bundle, trial, board, roots):
    manifest, _ = baseline.checked(stage)
    paths = {}
    for part in ('vendor_boot', 'vendor_dlkm'):
        order = manifest[part]
        if part == 'vendor_dlkm' and 'audio_ipi.ko' in board['modules']:
            order = ports.transport_first(order)
        for name in order:
            rel = part + '/lib/modules/' + name
            require(digest(stage / rel) == manifest['sha256'][rel], 'modified dependency ' + name)
            paths[name] = stage / rel
    require(not TARGETS.keys() & board['modules'].keys(), 'would override a display provider')
    paths.update(display_providers(drm))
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


def storage_guest(pair, fixture, busybox, log, board, files, mkfs):
    manual = ('dev_gc.ko', 'defrag_gc_ko.ko')
    script = 'set -eu\n' + ''.join('insmod /' + path + '\n' for path in files
                                    if Path(path).name not in manual)
    ram = board['ports'] == 'gc-test'
    script += f'ram={int(ram)}\n' + (ports.HERE / 'ports/gc_guest.sh').read_text()
    with tempfile.TemporaryDirectory(dir=log.parent) as tmp:
        base = Path(tmp).resolve()
        sample = base / 'gc.f2fs'
        with sample.open('xb') as out:
            out.truncate(128 << 20)
        subprocess.run([mkfs, '-q', '-t', '0', sample], check=True)
        client = base / 'gc_client'
        subprocess.run(['aarch64-linux-gnu-gcc', '-Os', '-static', '-Wall', '-Wextra', '-Werror',
                        ports.HERE / 'ports/gc_client.c', '-o', client], check=True)
        text = guest.run(pair / 'Image', fixture / 'lab.dtb', busybox, script,
                         {**files, sample.name: sample, client.name: client}, log,
                         registers=fixture / 'sram.bin', firmware=pair / 'tfa.bin', timeout=400)
    for name in manual:
        require(text.count(board['split_btf'][name] + '  /sys/kernel/btf/' + name[:-3] + '\n') == 3,
                'wrong live BTF: ' + name)
    require('GC-FAIL:' not in text and text.count('GC-PASS\n') == 1 and
            re.findall(r'^GC-RELOAD:(\d+)$', text, re.M) == ['1', '2', '3'] and
            re.findall(r'^GC-RAM:(\d+)$', text, re.M) == (['1', '2', '3'] if ram else []) and
            re.findall(r'^GC-DATA:(\w+) 16777216$', text, re.M) == ['create', 'verify'] and
            re.search(r'^GC-TRIM:[1-9]\d*$', text, re.M), 'incomplete storage run')


def execute(pair, bundle, stage, drm, trial, fixture, busybox, log, llvm=None, mkfs='mkfs.f2fs'):
    board = json.loads((trial / 'build.json').read_text())
    mode = board['ports']
    require(board['image'] == digest(pair / 'Image') == IMAGE_SHA and
            board['kernel_symvers'] == digest(bundle / 'vmlinux.symvers') == SYM_SHA and
            board['contract'] == ports.verify(bundle, trial, mode), 'wrong target or port')
    roots = {'fps-base': ['mtk_fpsgo_v3'], 'fps': ['fpsgo'], 'fps-test': ['fpsgo', 'fps_test'],
             'pnp': ['fpsgo', 'pnpmgr'], 'perf': ['fpsgo', 'pnpmgr', 'tran_fre'],
             'perf-test': ['fpsgo', 'fps_test', 'pnpmgr', 'tran_fre', 'perf_test']}
    if mode in ports.GC_MODES:
        files, versions = closure(stage, drm, bundle, trial, board, ['dev_gc', 'defrag_gc_ko'])
        storage_guest(pair, fixture, busybox, log, board, files, mkfs)
        print(f'{mode}: {len(files)} modules, {versions} versions, 3 reloads, 16 MiB F2FS verified')
        return
    require(mode in roots, 'unrecognized test')
    files, versions = closure(stage, drm, bundle, trial, board, roots[mode])
    manual = {'fpsgo.ko', 'fps_test.ko'} if mode in ('fps-test', 'perf-test') else set()
    if mode in ports.PERF_MODES:
        require(llvm, 'supply --llvm for the two PNP clients')
        manual.update(('pnpmgr.ko', 'tran_fre.ko', 'perf_test.ko'))
    module_count = len(files)
    script = 'set -eu\n' + ''.join('insmod /' + path + '\n' for path in files if Path(path).name not in manual)
    script += 'sha256sum /sys/kernel/btf/mtk_fpsgo_v3\n' + FPS_SYSFS
    if mode in ('fps-test', 'perf-test'):
        script += FPS_TEST
        if mode == 'perf-test':
            script += 'insmod fpsgo.ko\n'
    if mode == 'fps' or mode in ports.PERF_MODES:
        script += 'sha256sum /sys/kernel/btf/fpsgo\n'
    if mode in ports.PERF_MODES:
        script += PNP_TEST
        if mode != 'pnp':
            script += FORECAST_TEST
        script += PNP_EXIT
    with tempfile.TemporaryDirectory(dir=log.parent) as tmp:
        if mode in ports.PERF_MODES:
            src = ports.HERE / 'ports/pnp_client.c'
            files.update({p.name: p for p in clients(llvm, Path(tmp).resolve(), src)})
        text = guest.run(pair / 'Image', fixture / 'lab.dtb', busybox, script, files, log,
                         registers=fixture / 'sram.bin', firmware=pair / 'tfa.bin', timeout=400)
    require(text.count('FPS-SYSFS:OK\n') == 1 and
            board['split_btf'][ports.CORE] + '  /sys/kernel/btf/mtk_fpsgo_v3\n' in text,
            'missing sysfs or live BTF result')
    if mode in ('fps-test', 'perf-test'):
        frames, marker, _ = text.partition('FPS-LIFETIME:OK\n')
        check_frames(frames + marker, board['split_btf']['fpsgo.ko'])
    if mode == 'fps' or mode in ports.PERF_MODES:
        require(board['split_btf']['fpsgo.ko'] + '  /sys/kernel/btf/fpsgo\n' in text, 'wrong FPSGO')
    if mode in ports.PERF_MODES:
        rows = re.findall(r'PNP-OK:(32|64) (\d+)\n', text)
        require([r[0] for r in rows] == ['32', '64'] and int(rows[0][1]) >= 3900 and
                rows[0][1] == rows[1][1] and 'PNP-FAIL:' not in text and
                'PNP-RELOAD:OK\n' in text and 'PNP-DETACHED:OK\n' in text and
                board['split_btf']['pnpmgr.ko'] + '  /sys/kernel/btf/pnpmgr\n' in text,
                'PNP checks incomplete')
        print('PNP checks for each service ABI:', rows[0][1])
        if mode != 'pnp':
            require(text.count(board['split_btf']['tran_fre.ko'] + '  /sys/kernel/btf/tran_fre\n') == 3
                    and text.count('FRE-RELOAD:OK\n') == 1, 'missing forecast unload or BTF')
        if mode == 'perf-test':
            checks = re.findall(r'PERF-PASS:(\d+)', text)
            require(len(checks) == 3 and len(set(checks)) == 1 and int(checks[0]) > 200 and
                    'PERF-FAIL:' not in text, 'missing FBT, FSTB or forecast results')
            print('Policy checks per cycle:', checks[0])
    print(f'{mode}: {module_count} modules, {versions} symbol versions, live BTF and sysfs passed')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('pair', 'bundle', 'stage', 'drm', 'trial', 'fixture', 'busybox', 'log'):
        parser.add_argument(name, type=Path)
    parser.add_argument('--llvm', type=Path)
    parser.add_argument('--mkfs', default='mkfs.f2fs')
    execute(**vars(parser.parse_args()))
