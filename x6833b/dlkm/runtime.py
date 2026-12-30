#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Run the ARM64 clients and a controlled reclaim workload in a diskless guest."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import runpy
import subprocess
import sys
import tempfile

from guest import run

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
from module_abi import check_versions, read_symvers

REPORT = runpy.run_path(str(HERE.parent / 'report-bsp.py'))
CORE = ('transsion_tranlog', 'look_around', 'trans_sched')
PROVIDERS = ('mediatek_cpufreq_hw', 'scheduler', 'task_turbo', 'vip_engine')

START = '''set -eu
misc() {
    id=$(cat "/sys/class/misc/$1/dev")
    mknod "/dev/$1" c "${id%:*}" "${id#*:}"
}
btf() {
    sha256sum "/sys/kernel/btf/$1"
}
btf vmlinux
'''

SCHED = '''
sys=/proc/sys/kernel/sched_schedstats
saved=$(cat "$sys")
for mode in 0 1; do
    echo "$mode" >"$sys"
    test "$(cat "$sys")" = "$mode"
    echo SCHEDSTATS:$mode
    insmod /lib/modules/trans_sched.ko
    btf trans_sched
    misc trans_sched
    /runtime sched
    rm /dev/trans_sched
    rmmod trans_sched
    test ! -e /proc/trans_scheduler
    test ! -e /sys/class/misc/trans_sched
done
echo "$saved" >"$sys"
'''

CLOUD = '''
insmod /lib/modules/transsion_tranlog.ko
misc tranlog_cloudctl
insmod /lib/modules/look_around.ko observe=1
btf look_around
/runtime cloud
rmmod look_around
test ! -e /sys/module/look_around
insmod /lib/modules/look_around.ko observe=1
btf look_around
param=/sys/module/look_around/parameters
test "$(cat $param/enabled)" = N
'''

MEMORY = '''
mkdir /tmp/cg
mount -t cgroup2 none /tmp/cg
echo +memory >/tmp/cg/cgroup.subtree_control
mkdir /tmp/cg/pages
mknod /dev/loop0 b 7 0
losetup -r /dev/loop0 /sample.ext4
mount -t ext4 -o ro,noload /dev/loop0 /vendor_dlkm
control=/sys/kernel/mm/lru_gen/enabled
original=$(cat "$control")
for state in off native classic; do
    case "$state" in
    native) /runtime enable; echo 1 >"$control" ;;
    classic) echo 0 >"$control" ;;
    esac
    sh -c 'echo $$ >/tmp/cg/pages/cgroup.procs; exec /runtime reclaim'
    echo "PAGES:$state $(cat "$control") $(cat $param/walks) $(cat $param/hints) $(cat $param/native)"
done
echo "$original" >"$control"
umount /vendor_dlkm
losetup -d /dev/loop0
rmdir /tmp/cg/pages
umount /tmp/cg
'''

END = '''
rmmod look_around
rm /dev/tranlog_cloudctl
rmmod transsion_tranlog
test ! -e /sys/module/look_around
test ! -e /sys/module/transsion_tranlog
echo LIFECYCLE:PASS
'''


def make_sample(work):
    root = work / 'input'
    root.mkdir()
    with (root / 'fixture').open('wb') as fp:
        for i in range(8192):
            fp.write(bytes([i % 251 + 1]) * 4096)
    dest = work / 'sample.ext4'
    subprocess.run(['mkfs.ext4', '-q', '-b', '4096', '-O', '^has_journal', '-d', root,
                    '-U', 'e64d9b72-0c21-40d0-a4c9-3ef9c9b53945', dest, '48M'], check=True)
    return dest


def checks(text, build, memory):
    if re.search('BTF mismatch|distilled base BTF|not available|module verification failed', text, re.I):
        raise ValueError('guest BTF or module verification error')
    for name in ('vmlinux', 'trans_sched', 'look_around'):
        target = build['base_btf'] if name == 'vmlinux' else build['split_btf'][name + '.ko']
        if text.count(f'{target}  /sys/kernel/btf/{name}\n') != (1 if name == 'vmlinux' else 2):
            raise ValueError(f'guest BTF does not match {name}')
    states = re.findall(r'^SCHEDSTATS:(\d+)$', text, re.M)
    reports = re.findall(r'^ACCOUNT tid=\d+ ns=(\d+) sum=(\d+)$', text, re.M)
    stats = re.findall(r'^SCHED:PASS records=0 requests=(\d+) expired=(\d+)$', text, re.M)
    if (states != ['0', '1'] or len(reports) != 2 or len(stats) != 2 or
            text.count('CLOUD:PASS') != 1 or text.count('LIFECYCLE:PASS') != 1):
        raise ValueError('missing client result')
    result = {'schedstats': {key: {'burst_ns': int(ns), 'sum_ns': int(total),
                                   'requests': int(requests), 'expired': int(expired)}
                             for key, (ns, total), (requests, expired) in zip(states, reports, stats)}}
    if memory:
        pages = re.findall(r'^PAGES:(\w+) (0x[0-9a-f]+) (\d+) (\d+) (\d+)$', text, re.M)
        if [p[0] for p in pages] != ['off', 'native', 'classic'] or text.count('RECLAIM:PASS') != 3:
            raise ValueError('missing reclaim workload result')
        result['memory'] = {key: {'mglru': int(mode, 16), 'walks': int(walks),
                                  'hints': int(hints), 'native': int(native)}
                            for key, mode, walks, hints, native in pages}
        off, on, classic = result['memory'].values()
        if (off['walks'] or off['hints'] or off['native'] or not on['mglru'] or on['hints'] or
                not on['native'] or classic['mglru'] or not classic['hints'] or
                classic['native'] != on['native']):
            raise ValueError(f'unexpected reclaim results {pages}')
    return result


def execute(bundle, oem, fixture, busybox, log, firmware, coexist=False, memory=False):
    build = json.loads((oem / 'build.json').read_text())
    mods = REPORT['inventory']([bundle / 'modules'])
    for name in CORE[1:]:
        path = oem / (name + '.ko')
        if hashlib.sha256(path.read_bytes()).hexdigest() != build['modules'][path.name]:
            raise ValueError(f'input changed: {name}')
        mods[name] = [REPORT['read_module'](path)]
    magic = mods['look_around'][0].vermagic
    order, errors = REPORT['dependency_order']((PROVIDERS if coexist else ()) + CORE, mods, magic)
    if errors:
        raise ValueError(errors)
    selected = [REPORT['choose_module'](k, mods, magic) for k in order]
    count, errors = check_versions(selected, read_symvers(bundle / 'vmlinux.symvers'))
    if errors:
        raise ValueError(errors)
    files = {'lib/modules/' + mod.path.name: mod.path for mod in selected}
    script = START + ''.join(f'insmod /lib/modules/{m.path.name}\n' for k, m in zip(order, selected)
                             if k not in CORE)
    if coexist:
        script += ''.join(f'grep -q "^{key} .* Live " /proc/modules\n' for key in PROVIDERS)
    script += SCHED + CLOUD + (MEMORY if memory else '/runtime enable\n') + END
    with tempfile.TemporaryDirectory(dir=log.parent) as temp:
        work = Path(temp).resolve()
        files['runtime'] = work / 'runtime'
        subprocess.run(['aarch64-linux-gnu-gcc', '-static', '-pthread', '-Os', '-Wall', '-Wextra',
                        '-Werror', HERE / 'runtime.c', '-o', files['runtime']], check=True)
        if memory:
            files['sample.ext4'] = make_sample(work)
        text = run(bundle / 'Image.gz', fixture / 'lab.dtb', busybox, script, files, log,
                   timeout=420, registers=fixture / 'sram.bin', firmware=firmware)
    result = checks(text, build, memory)
    result.update(modules=order, versions=count)
    with log.with_suffix('.results.json').open('x') as output:
        json.dump(result, output, indent=2)
        output.write('\n')
    print(result)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ('bundle', 'oem', 'fixture', 'busybox', 'log'):
        parser.add_argument(arg, type=Path)
    parser.add_argument('--firmware', type=Path, required=True)
    parser.add_argument('--coexist', action='store_true')
    parser.add_argument('--memory', action='store_true')
    execute(**vars(parser.parse_args()))
