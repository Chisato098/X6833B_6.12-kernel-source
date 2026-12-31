#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Observe V753 timed_output and LED commands with an emulated AW8622X."""
import argparse
import json
from pathlib import Path
import re
import struct
import subprocess
import tempfile

import board_dt
from build import digest, module_versions, read_symvers
import guest
from pair import HERE, require

BASE = '10930dc3e3decba697405cb2d8c5ea35f4287fd80b709c8e0ee01b44ffa6c97d'
TARGET = 'e69fd0084cc01361b436c93279fe1c26cbb0bbd25678d0da630815204a9346c4'
FIRMWARE = '5eccaa1ea11aea31ac73f84bbea30f324b2a65fd14930e9df2049f1f998f6a23'


def fixture(merged, virt, dtb, bootmode):
    require(digest(merged) == board_dt.IO_MERGED, 'need the TEST22 merged DT')
    nodes = board_dt.decode(merged)
    bus, = re.findall(r'^\t{2}i2c@1101a000 \{.*?^\t{2}\};', nodes, re.M | re.S)
    node, = [n for n in re.findall(r'^\t{3}awinic_haptic@58 \{.*?^\t{3}\};', bus, re.M | re.S)
             if 'status = "okay";' in n]
    require('reset-gpio = <0x48 0x9f 0x00>;' in node and 'irq-gpio = <0x48 0x0e 0x00>;' in node,
            'unexpected AW GPIOs')
    root = board_dt.decode(virt / 'lab.dtb')
    if bootmode != 'missing':
        tag = struct.pack('<IIII', 16, 0x41000802, int(bootmode), 2).hex(' ')
        require(root.count('chosen {') == 1, 'no chosen node')
        root = root.replace('chosen {', 'chosen { atag,boot = [' + tag + '];')
    # LK supplies the device's calibration. This virtual value stays in QEMU.
    node = node.replace('aw8622x_vib_lk_f0_cali = <0x00>;', 'aw8622x_vib_lk_f0_cali = <0x39>;')
    dts = root[:root.rindex('};')] + '''
        awbus {
            compatible = "x6833b,aw-virt";
            #address-cells = <1>; #size-cells = <0>;
            gpio-controller; #gpio-cells = <2>; phandle = <0x48>;
    ''' + node + '\n};\n};\n'
    subprocess.run(['dtc', '-q', '-Idts', '-Odtb', '-o', dtb, '-'], input=dts, text=True, check=True)


SCRIPT = '''set -eu
mkdir -p /lib/firmware
mv /aw8622x_haptic.bin /lib/firmware/
insmod /aw-virt.ko
insmod /aw862xx_haptic.ko
v=/sys/class/leds/vibrator
e=/sys/class/timed_output/vibrator/enable
test -e "$v/activate"
test -e "$e"
if echo 65 >"$e"; then exit 1; fi
for i in $(seq 1 100); do
    dmesg | grep -q 'ram_num = 5' && break
    sleep 0.1
done
test "$(cat "$v/ram_num")" = 'ram_num = 5'
echo 40 >"$v/duration"
echo 1 >"$v/activate"
sleep 0.15
echo 65 >"$e"
sleep 0.15
echo 1500 >"$e"
sleep 0.15
echo "REMAINING:$(cat "$e")"
echo 0 >"$e"
sleep 0.1
cancel=$(cat "$e")
echo "CANCEL:$cancel"
test "$cancel" = 0
dmesg | grep 'AW-' | tail -1 | grep -q AW-STOP
echo 250 >"$e"
sleep 0.55
test "$(cat "$e")" = 0
@EXPIRY@
if echo -1 >"$e"; then exit 1; fi
echo 65000 >"$e"
sleep 0.15
echo "LIMIT:$(cat "$e")"
rmmod aw862xx_haptic
test ! -e "$e" && test ! -e "$v/activate"
dmesg | grep -E 'AW-(GO|STOP)|ram_num = 5|ram_config:|ram data check sum'
'''


def execute(pair, bundle, virt, busybox, merged, firmware, model, driver, log, mode):
    require(digest(firmware) == FIRMWARE and firmware.name == 'aw8622x_haptic.bin', 'wrong RAM image')
    require(digest(driver) in (BASE, TARGET), 'unexpected driver')
    probe = model / 'aw-virt.ko'
    info = json.loads((model / 'build.json').read_text())
    require(info['source_sha256'] == {'aw-virt.c': digest(HERE / 'aw-virt.c')} and
            info['module_sha256'] == {probe.name: digest(probe)}, 'wrong QEMU adapter')
    versions = read_symvers(bundle / 'vmlinux.symvers')
    for path in (driver, probe):
        imports, exports = module_versions(path)
        require(imports and not exports and all(versions.get(k) == v for k, v in imports.items()), 'wrong CRC')
    with tempfile.TemporaryDirectory(dir=log.parent) as tmp:
        dtb = Path(tmp) / 'virt.dtb'
        fixture(merged, virt, dtb, mode)
        expiry = "dmesg | grep 'AW-' | tail -1 | grep -q AW-STOP" if digest(driver) == TARGET and mode == '0' else ''
        text = guest.run(pair / 'Image', dtb, busybox, SCRIPT.replace('@EXPIRY@', expiry),
                         {p.name: p for p in (firmware, driver, probe)},
                         log, registers=virt / 'sram.bin', firmware=pair / 'tfa.bin')
    remaining, = re.findall(r'^REMAINING:(\d+)$', text, re.M)
    limit, = re.findall(r'^LIMIT:(\d+)$', text, re.M)
    starts = re.findall(r'AW-GO: seq=(\d+) loop=(\d+) gain=(\d+)', text)
    require('ram data check sum pass' in text and len(starts) == 5 and
            starts[:2] == [('1', '0', '128')] * 2, 'short pulse or firmware error')
    if digest(driver) == BASE or mode != '0':
        require(remaining == limit == '0' and starts == [('1', '0', '128')] * 5, 'changed recovery behavior')
    else:
        require(0 < int(remaining) <= 1500 and 1500 < int(limit) <= 2000 and
                starts[2:] == [('4', '15', '128')] * 3, 'long pulse or gain error')
        events = re.findall(r'AW-(GO|STOP)\b', text)
        require(events[-1] == 'STOP' and all('STOP' in section for section in
                ''.join(events).split('GO')[1:]), 'missing stop')
    print(mode, 'remaining', remaining, 'I2C sequence, loop, gain:', starts)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for key in 'pair bundle virt busybox merged firmware model driver log'.split():
        parser.add_argument(key, type=Path)
    parser.add_argument('--mode', choices=('0', '2', 'missing'), default='0')
    execute(**vars(parser.parse_args()))
