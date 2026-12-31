#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Verify X6833B EEPROM read bounds and I2C addresses in a diskless guest."""
import argparse
import json
from pathlib import Path
import re
import struct
import subprocess
import tempfile

from elftools.elf.elffile import ELFFile

import board_dt
from build import digest, module_versions, read_symvers
import guest
from pair import HERE, require

SOURCE = HERE / 'peripheral'
STOCK = '1058aade97cd684d4cda4d8f045475d27b159c293263b38c0b5e650ab35c6a52'
TARGET = 'd8ae306aff7073bf149a083686d5ebfe70ec9adad6944a6950e496c35aa14701'


def fixture(merged, virt, dtb, stock):
    require(digest(merged) == board_dt.IO_MERGED and digest(stock) == STOCK, 'wrong DT or OEM module')
    with stock.open('rb') as stream:
        elf = ELFFile(stream)
        table, = elf.get_section_by_name('.symtab').get_symbol_by_name('g_camCalList')
        begin = table['st_value']
        raw = elf.get_section(table['st_shndx']).data()[begin:begin + table['st_size']]
        rows = [(sid, addr >> 1, size or 8192) for sid, addr, size in struct.iter_unpack('<II8xI12x', raw)
                if sid in (0x1631, 0x1634, 0x566442, 0x2e0)]
        require(rows == [(0x1631, 0x51, 8192), (0x1634, 0x51, 8192), (0x566442, 0x50, 16384)],
                'unexpected EEPROM layout')
    root = board_dt.decode(virt / 'lab.dtb')
    nodes = re.findall(r'^\t{3}camera_eeprom[01]@5[01] \{.*?^\t{3}\};', board_dt.decode(merged), re.M | re.S)
    require(len(nodes) == 2 and all('status = "okay";' in n for n in nodes), 'missing EEPROM nodes')
    dts = root[:root.rindex('};')] + '''
        calbus {
            compatible = "x6833b,cal-virt";
            #address-cells = <1>; #size-cells = <0>;
    ''' + re.sub(r'phandle = <.*?>;', '', '\n'.join(nodes)) + '\n};\n};\n'
    subprocess.run(['dtc', '-q', '-Idts', '-Odtb', '-o', dtb, '-'], input=dts, text=True, check=True)


SCRIPT = '''set -eu
insmod /cal-virt.ko
for round in 1 2; do
    insmod /camera_eeprom.ko
    for i in 0 1; do
        dev=$(cat /sys/class/camera_eepromdrv$i/camera_eeprom$i/dev)
        mknod /dev/camera_eeprom$i c "${dev%:*}" "${dev#*:}"
    done
    /cal32
    /cal64
    rm /dev/camera_eeprom0 /dev/camera_eeprom1
    rmmod camera_eeprom
    test ! -e /sys/class/camera_eepromdrv0
    test ! -e /sys/class/camera_eepromdrv1
done
'''


def execute(pair, bundle, virt, busybox, merged, stock, ndk, model, driver, log):
    require(digest(driver) == TARGET, 'unexpected EEPROM driver')
    probe = model / 'cal-virt.ko'
    info = json.loads((model / 'build.json').read_text())
    require(info['source_sha256'] == {'cal-virt.c': digest(SOURCE / 'cal-virt.c')} and
            info['module_sha256'] == {probe.name: digest(probe)}, 'wrong QEMU adapter')
    versions = read_symvers(bundle / 'vmlinux.symvers')
    for path in (driver, probe):
        imports, exports = module_versions(path)
        require(imports and not exports and all(versions.get(k) == v for k, v in imports.items()), 'wrong CRC')
    files = {p.name: p for p in (driver, probe)}
    with tempfile.TemporaryDirectory(dir=log.parent) as tmp:
        dtb = Path(tmp) / 'virt.dtb'
        fixture(merged, virt, dtb, stock)
        for bits, arch in ((32, 'armv7a-linux-androideabi'), (64, 'aarch64-linux-android')):
            path = Path(tmp) / f'cal{bits}'
            subprocess.run([ndk / 'bin' / (arch + '31-clang'), '-Wall', '-Werror', '-O2', '-static',
                            SOURCE / 'cal-test.c', '-o', path], check=True)
            files[path.name] = path
        text = guest.run(pair / 'Image', dtb, busybox, SCRIPT, files, log,
                         registers=virt / 'sram.bin', firmware=pair / 'tfa.bin')
    require(re.findall('^CAL-OK:(.*)$', text, re.M) == [f'{bits}:{case}' for bits in (32, 64)
            for case in ('566442:16384', '1631:8192', '1634:8192')] * 2, 'incomplete EEPROM tests')
    print('ARM32/64: OV64B40 16 KiB, HI1631Q/HI1634Q 8 KiB, short transfer, bounds, wrong slot, two loads')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for key in 'pair bundle virt busybox merged stock ndk model driver log'.split():
        parser.add_argument(key, type=Path)
    execute(**vars(parser.parse_args()))
