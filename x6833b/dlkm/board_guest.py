#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Exercise late board drivers alongside the production display providers on diskless virt."""
import argparse
import json
from pathlib import Path
import re
import subprocess
import tempfile

import board_dt
import guest
import ports
import runtime
from build import HERE, digest
from display_image import MERGED
from pair import IMAGE_SHA, SYM_SHA, require
from ports_guest import closure
from test9_stage import REPORT, check_versions, norm, read_symvers

TESTS = HERE.parent / 'tests'
MISC = HERE.parents[1] / 'kernel_device_modules-6.12/drivers/misc'
POLICY = ['fair', 'look_around', 'shrink_slabd', 'trans_sched']
DEVICES = ['fs3xxx_haptic', 'vcp']
RAM = ('lifecycle', 'ff', 'rtp', 'stream')


def bindings(tree):
    def get(node, name, kind='s'):
        return subprocess.check_output(['fdtget', '-t', kind, tree, node, name], text=True).strip()

    require(digest(tree) in (MERGED, board_dt.MERGED, *board_dt.RELAY_TREES), 'expected a verified merged tree')
    fs = '/v908-legacy/legacy-i2c6/fshaptic@34'
    aw = '/soc/i2c@1101a000/awinic_haptic@58'
    vcp = '/soc/vcp@1ec00000'
    require(get('/v908-legacy', 'status') == 'disabled' and
            get(fs, 'compatible') == 'foursemi,fshaptic' and get(fs, 'reg', 'x') == '34' and
            get(fs, 'fs3001_rtp_max', 'u') == '3' and get(fs, 'fs3001_rtp_time', 'u') == '20 20 20' and
            get(aw, 'status') == 'okay' and get(aw, 'compatible') == 'awinic,haptic_nv' and
            get(aw, 'reg', 'x') == '58', 'unexpected haptic selection')
    require(get(vcp, 'compatible') == 'mediatek,vcp' and get(vcp, 'status') == 'okay' and
            get(vcp, 'vcp-support', 'u') == '0' and
            get('/scp_audio_mbox@107ff000', 'compatible') == 'mediatek,scp_audio_mbox' and
            get('/scp_audio_mbox@107ff000', 'status') == 'disabled' and
            get('/snd_scp_audio', 'compatible') == 'mediatek,snd_scp_audio' and
            get('/snd_scp_audio', 'status') == 'disabled', 'review audio and VCP availability')


def haptic_nodes():
    # This is an I2C RAM model, not a change to the phone DT. The 170 Hz
    # calibration sample is simulated by a 2258-count period in the supplier.
    lines = ['fs3001-lifecycle-fixture {', 'fs_gpio: gpio { gpio-controller; #gpio-cells = <2>; };']
    for name, mode, trim in [('active', 2, 144), ('noirq', 2, 144), ('alternate', 2, 144),
                             ('bad-rtp', 2, 144), ('bad-registers', 2, 144), ('boot-self', 0, 0),
                             ('boot-dts-zero', 2, 0), ('boot-cmdline', 1, 0),
                             ('boot-bad-mode', 3, 0), ('boot-bad-trim', 2, 256)]:
        lines.extend([name + ' {', 'reset-gpio = <&fs_gpio 0 0>;', 'fs3001_f0_ref = <1700>;',
                      f'fs3001_lk_f0_cali = <{trim}>;', f'fs3001_f0_cali_data_mode = <{mode}>;',
                      'fs3001_rtp_id_boundary = <0>;', 'fs3001_rtp_time = <20 20 20>;',
                      'fs3001_duration_time = <30 60 90>;',
                      f'fs3001_rtp_max = <{4 if name == "bad-rtp" else 3}>;'])
        if name == 'active':
            lines.append('irq-gpio = <&fs_gpio 1 0>;')
        if name == 'alternate':
            lines.append('fs3001_i2c_addr = <0x5b>;')
        if name == 'bad-registers':
            lines.append('fs3001_reg_inits = <0x1000000 0 0 0 0 0 0 0 0 0>;')
        lines.append('};')
    key = 'fs3001_lk_f0_cali='
    args = {'decimal': '144', 'hex': '0x91', 'octal': '0222', 'zero': '0', 'byte-max': '255',
            'duplicate': '1 ' + key + '2', 'overflow': '256', 'negative': '-1', 'malformed': '8x',
            'empty': '', 'long': '1' * 2048}
    lines.append('boot-f0 { absent {}; nonul { bootargs = [31]; }; embedded-nul { bootargs = [31 00 32 00]; };')
    for name, arg in args.items():
        lines.append(name + ' { bootargs = "' + key + arg + '"; };')
    lines.append(r'quoted-other { bootargs = "other=\"test fs3001_lk_f0_cali=1\""; }; }; };')
    return '\n'.join(lines)


def tree_file(base, work, mode):
    dts = subprocess.check_output(['dtc', '-q', '-I', 'dtb', '-O', 'dts', base], text=True)
    nodes = '''tran-sched-fixture {};
        vcp { compatible = "mediatek,vcp"; vcp-support = <0>; status = "okay"; };
        vcp-aux { compatible = "mediatek,vcp-io-vdec"; vcp-support = <2>; };
        snd_scp_audio { compatible = "mediatek,snd_scp_audio"; status = "disabled"; };
    '''
    if mode in RAM:
        nodes += haptic_nodes()
    tree = work / 'board.dtb'
    subprocess.run(['dtc', '-q', '-I', 'dts', '-O', 'dtb', '-o', tree, '-'], check=True,
                   input=(dts[:dts.rindex('};')] + nodes + '\n};\n').encode())
    return tree


def client(files, work, name, source, inc):
    dest = work / name
    subprocess.run(['aarch64-linux-gnu-gcc', '-static', '-pthread', '-Os', '-Wall', '-Wextra',
                    '-Werror', '-I', inc, source, '-o', dest], check=True)
    files[name] = dest


DEVICE_SCRIPT = '''
test -d /sys/bus/i2c/drivers/haptic_nv
test -d /sys/bus/platform/devices/vcp
test -d /sys/bus/platform/devices/vcp-aux
for pass in 1 2 3; do
    insmod /lib/modules/vcp.ko
    btf vcp
    test -d /sys/bus/platform/drivers/vcp
    test ! -e /sys/bus/platform/devices/vcp/driver
    test ! -e /sys/bus/platform/devices/vcp-aux/driver
    test ! -e /sys/class/misc/vcp
    insmod /lib/modules/fs3xxx_haptic.ko
    btf fs3xxx_haptic
    test -d /sys/bus/i2c/drivers/fshaptic
    test ! -e /proc/tiktap_buf
    test ! -e /sys/class/leds/foursemi_vibrator
    insmod /scp-audio-iter-test.ko
    test "$(cat /sys/module/scp_audio_iter_test/parameters/cases)" = 23325
    rmmod scp_audio_iter_test
    rmmod fs3xxx_haptic
    rmmod vcp
    test ! -e /sys/bus/platform/drivers/vcp
    test ! -e /sys/bus/platform/drivers/vcp_io_vdec
    test ! -e /sys/bus/i2c/drivers/fshaptic
    test -d /sys/bus/i2c/drivers/haptic_nv
    echo DEVICES:$pass
done
'''

FAIR = '''
insmod /lib/modules/fair.ko
btf fair
insmod /tran-sched-probe.ko
timeout 90 /tran-sched-io
rmmod tran_sched_probe
if rmmod fair; then exit 50; fi
test -d /sys/module/fair
'''

SLAB = '''
insmod /lib/modules/shrink_slabd.ko
btf shrink_slabd
/runtime slab
rmmod shrink_slabd
insmod /lib/modules/shrink_slabd.ko
btf shrink_slabd
slab=/sys/module/shrink_slabd/parameters
test "$(cat $slab/enabled)" = N
echo 1 >$slab/enabled
test "$(cat $slab/queued)" = 0
'''

PRESSURE = '''
test "$(cat $slab/queued)" = 0
timeout 120 /runtime pressure
echo 0 >$slab/enabled
for n in $(seq 1 100); do
    test "$(cat $slab/completed)" != "$(cat $slab/queued)" || break
    sleep 0.05
done
echo "SLAB:$(cat $slab/queued) $(cat $slab/completed) $(cat $slab/synchronous_fallbacks) $(cat $slab/reclaimed)"
rmmod shrink_slabd
test ! -e /sys/module/shrink_slabd
'''


def execute(pair, bundle, stage, drm, trial, probes, merged, fixture, busybox, mode, log):
    bindings(merged)
    board, tests = [json.loads((p / 'build.json').read_text()) for p in (trial, probes)]
    require(board['image'] == tests['image'] == digest(pair / 'Image') == IMAGE_SHA and
            board['kernel_symvers'] == tests['kernel_symvers'] == digest(bundle / 'vmlinux.symvers') == SYM_SHA
            and tests['ports'] == 'board-test', 'wrong board or test probes')
    selected = POLICY if mode == 'policy' else DEVICES
    roots = [*runtime.PROVIDERS, 'transsion_tranlog'] if mode == 'policy' else ['aw862xx_haptic']
    board['modules'] = {k + '.ko': board['modules'][k + '.ko'] for k in selected}
    files, _ = closure(stage, drm, bundle, trial, board, roots + selected)
    script = runtime.START + ''.join(f'insmod /{path}\n' for path in files
                                     if norm(Path(path).name) not in [*selected, 'transsion_tranlog'])
    probe = {'policy': 'tran-sched-probe', 'devices': 'scp-audio-iter-test'}.get(mode, 'fs3001-lifecycle-test')
    p = probes / (probe + '.ko')
    require(digest(p) == tests['modules'][p.name], 'modified fixture')
    files[p.name] = p
    count, errors = check_versions([REPORT['read_module'](f) for f in files.values()],
                                   read_symvers(bundle / 'vmlinux.symvers'))
    require(not errors, str(errors[:4]))
    with tempfile.TemporaryDirectory(dir=log.parent) as tmp:
        work = Path(tmp).resolve()
        tree = tree_file(fixture / 'lab.dtb', work, mode)
        if mode == 'policy':
            client(files, work, 'tran-sched-io', TESTS / 'tran-sched-io.c', MISC / 'transsion/tran_sched')
            client(files, work, 'runtime', HERE / 'runtime.c', HERE)
            files['sample.ext4'] = runtime.make_sample(work)
            script += FAIR + runtime.CLOUD + SLAB + runtime.SCHED + runtime.MEMORY + PRESSURE + runtime.END
        elif mode == 'devices':
            script += DEVICE_SCRIPT
        else:
            files['fs3xxx_haptic.ko'] = files.pop('lib/modules/fs3xxx_haptic.ko')
            if mode in ('ff', 'stream'):
                name = f'fs3001-{mode}-io'
                client(files, work, name, TESTS / (name + '.c'), MISC / 'fs3xxx_haptic')
            if mode == 'ff':
                # Exercise request_firmware with the RAM supplier's byte counter.
                files['vector'] = work / 'vector'
                files['vector'].write_bytes(bytes((i * 29 + 7) & 255 for i in range(64)))
                script += 'mkdir /lib/firmware\ncp /vector /lib/firmware/fs3001_1.bin\n'
            script += (TESTS / ('fs3001-' + mode + '-test.sh')).read_text()
        text = guest.run(pair / 'Image', tree, busybox, script, files, log, timeout=480,
                         registers=fixture / 'sram.bin', firmware=pair / 'tfa.bin')
    if mode == 'policy':
        result = runtime.checks(text, board, True)
        rows = re.findall(r'^TRAN-SCHED client cases=(\d+) result=0$', text, re.M)
        pairs = re.findall(r'^TRAN-SCHED pair=(\S+) cpu=(\d+) scenes=2,3,6 restored=1 exit=1$', text, re.M)
        require(pairs == [('ion.XOSLauncher', '7'), ('surfaceflinger', '6')], 'missing animation pair')
        slab = re.findall(r'^SLAB:(\d+) (\d+) (\d+) (\d+)$', text, re.M)
        require(len(rows) == 1 and int(rows[0]) >= 211 and len(slab) == 1 and
                int(slab[0][0]) > 0 and slab[0][0] == slab[0][1], 'incomplete scene or reclaim checks')
        print(result, 'scene checks', rows[0], 'slab counters', slab[0])
    elif mode == 'devices':
        require(re.findall('^DEVICES:(.)$', text, re.M) == list('123'), 'missing device cycles')
    else:
        passes = re.findall(r'^FS3001-\w+ pass=(\d+) cases=(\d+)$', text, re.M)
        require('DRIVERS result=0\n' in text and not re.search(r'FS3001-\w+ FAIL', text) and
                [n for n, _ in passes] == list('123') and all(int(n) >= 1000 for _, n in passes),
                'failed haptics test')
        clients = re.findall(r'io-cases=(\d+) result=0', text)
        require(len(clients) == (3 if mode in ('ff', 'stream') else 0), 'missing haptic client')
        print(passes, clients)
    if mode not in RAM:
        for name in selected:
            n = 3 if mode == 'devices' else (1 if name == 'fair' else 2)
            require(text.count(board['split_btf'][name + '.ko'] + '  /sys/kernel/btf/' + name + '\n') == n,
                    'wrong live BTF: ' + name)
    print(mode, count, 'versions checked')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ('pair', 'bundle', 'stage', 'drm', 'trial', 'probes', 'merged', 'fixture', 'busybox', 'log'):
        parser.add_argument(key, type=Path)
    parser.add_argument('--mode', required=True, choices=('policy', 'devices', *RAM))
    execute(**vars(parser.parse_args()))
