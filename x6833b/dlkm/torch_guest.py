#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the X6833B flashlight core and AW36515 on a RAM-only QEMU bus."""
import argparse
import json
from pathlib import Path
import re
import subprocess
import tempfile

import board_dt
from build import HERE, digest
import diagnostic_boot
from display_image import TEST25
import guest
from pair import require, SYM_SHA
from stock_guest import PERIPHERALS, VIDEO_STAGES
from test9_stage import ANDROID, REPORT, check_versions, norm, read_symvers

DRIVER = 'flashlights-aw36515.ko'


def fixture(merged, virt, dtb):
    require(digest(merged) == board_dt.IO_MERGED, 'wrong merged DT')
    dts = board_dt.decode(merged)

    def node(name, depth=3):
        prefix = '^' + '\t' * depth
        item, = re.findall(prefix + name + r' \{.*?' + prefix + r'\};', dts, re.M | re.S)
        return item

    core = node('flashlight_core', 1)
    dup = node('flashlight')
    driver = node('flashlights_aw36515')
    client = node('strobe_main@63')
    require('status = "disabled";' in dup and 'status = "okay";' in driver and
            'compatible = "mediatek,strobe_main";' in client, 'wrong strobe declarations')
    pins = '\n'.join(node('aw36515' + n) for n in ('default', 'hwen_high', 'hwen_low'))
    base = board_dt.decode(virt / 'lab.dtb')
    data = base[:base.rindex('};')] + core + '''
        soc { compatible = "simple-bus";
            odm { compatible = "simple-bus";
    ''' + dup + driver + '''
            };
        };
        torchbus {
            compatible = "x6833b,torch-virt";
    ''' + pins + '''
            i2c-bus { #address-cells = <1>; #size-cells = <0>;
    ''' + client + '\n };\n };\n };\n'
    subprocess.run(['dtc', '-q', '-Idts', '-Odtb', '-o', dtb, '-'], input=data, text=True, check=True)


SCRIPT = '''
test -e /sys/bus/platform/devices/flashlight_core/driver
test ! -e /sys/bus/platform/devices/soc:odm:flashlight
node=/sys/class/flashlight_core/flashlight
dev=$(cat "$node/dev")
mknod /dev/flashlight c "${dev%:*}" "${dev#*:}"
insmod /torch-virt.ko
p=/sys/module/torch_virt/parameters
a=/sys/devices/virtual/torch/torch/torch_level
b=/sys/devices/virtual/sub_torch/sub_torch/sub_torch_level
state() {
    result="$(cat "$p/hwen"):$(cat "$p/enable"):$(cat "$p/main_level"):$(cat "$p/sub_level")"
    echo "HWEN:REGS:$result"
    test "$result" = "$1"
    test "$(cat "$p/errors")" = 0
}
for pass in 1 2; do
    insmod /flashlights-aw36515.ko
    test -e /sys/bus/platform/devices/soc:odm:flashlights_aw36515/driver
    test -e /sys/bus/i2c/devices/*-0063/driver
    cat "$node/flashlight_capability"
    test -e "$a" && test -e "$b"
    state 0:0:0:0
    echo 1 >"$a"
    state 1:10:15:0
    echo 2 >"$a"
    state 1:10:48:0
    echo 1 >"$b"
    state 1:11:48:127
    echo 0 >"$a"
    state 1:9:48:127
    echo 0 >"$b"
    state 0:0:0:0
    /torch32
    /torch64
    echo 1 >"$p/nack"
    if echo 1 >"$a"; then echo TORCH-NACK:accepted; else echo TORCH-NACK:rejected; fi
    echo "TORCH-REPORTED:$(cat "$a")"
    state 0:0:0:0
    echo 0 >"$p/nack"
    echo 0 >"$a"
    echo 1 >"$b"
    state 1:9:0:127
    rmmod flashlights_aw36515
    test ! -e "$a" && test ! -e "$b"
    state 0:0:0:0
done
echo TORCH-REMOVED
'''


def execute(boot, diagnostic, pair, bundle, virt, busybox, fiptool, package, ndk, model, log):
    stage = package / 'stage'
    require(digest(stage / 'stages.json') == VIDEO_STAGES[TEST25, PERIPHERALS] and
            digest(bundle / 'vmlinux.symvers') == SYM_SHA, 'need TEST25 and matching exports')
    manifest = json.loads((stage / 'stages.json').read_text())
    mods = {}
    for part in ('vendor_boot', 'vendor_dlkm'):
        for name in manifest[part]:
            path = part + '/lib/modules/' + name
            require(digest(stage / path) == manifest['sha256'][path], 'wrong staged module ' + name)
            mods[norm(name)] = REPORT['read_module'](stage / path)
    keys = ANDROID['ordered'](mods, [norm(DRIVER)])
    probe = model / 'torch-virt.ko'
    info = json.loads((model / 'build.json').read_text())
    require(info['source_sha256'] == {'torch-virt.c': digest(HERE / 'torch-virt.c')} and
            info['module_sha256'] == {probe.name: digest(probe)}, 'wrong QEMU adapter')
    targets = [mods[k] for k in keys]
    versions, errors = check_versions(targets + [REPORT['read_module'](probe)],
                                      read_symvers(bundle / 'vmlinux.symvers'))
    require(not errors and keys[-1] == norm(DRIVER), str(errors[:5]))
    files = {m.path.name: m.path for m in targets}
    files[probe.name] = probe
    script = 'set -eu\n' + ''.join(f'insmod /{m.path.name}\n' for m in targets[:-1]) + SCRIPT
    header = HERE.parent.parent / 'kernel_device_modules-6.12/drivers/misc/mediatek/flashlight'
    with tempfile.TemporaryDirectory(dir=log.parent) as tmp:
        work = Path(tmp).resolve()
        dtb = work / 'virt.dtb'
        fixture(package / 'merged.dtb', virt, dtb)
        for bits, arch in ((32, 'armv7a-linux-androideabi'), (64, 'aarch64-linux-android')):
            path = work / f'torch{bits}'
            subprocess.run([ndk / 'bin' / (arch + '31-clang'), '-Wall', '-Werror', '-O2', '-static',
                            '-I', header, HERE / 'torch-test.c', '-o', path], check=True)
            files[path.name] = path
        kernel, firmware = diagnostic_boot.guest_inputs(boot, bundle, pair, pair / 'tfa.bin', files,
                                                        work, (diagnostic, fiptool))
        text = guest.run(kernel, dtb, busybox, script, files, log, registers=virt / 'sram.bin',
                         firmware=firmware, request_enforcing=True, timeout=300)
    require(re.findall('^TORCH-OK:(.*)$', text, re.M) == [f'{bits}:{case}' for bits in (32, 64)
            for case in ('1:30', '2:2')] * 2 and text.count('TORCH-REMOVED\n') == 1,
            'missing torch channel, client or removal')
    print(len(keys), 'board modules,', versions, 'versions; two channels ARM32/64;',
          re.findall(r'^TORCH-(?:NACK|REPORTED):.*$', text, re.M))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for key in 'boot diagnostic pair bundle virt busybox fiptool package ndk model log'.split():
        parser.add_argument(key, type=Path)
    execute(**vars(parser.parse_args()))
