#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Compare TEST19 and the board fix with the real NFC module and regulator core."""
import argparse
import json
from pathlib import Path
import re
import subprocess
import tempfile

import board_dt
from build import digest, module_versions
import guest
from mmqos_guest import cells
from pair import HERE, require
from stock_stage import read_symvers

NFC = '/soc/i2c@11015000/nfc_nxp@28'
BIAS = '/soc/pwrap@10026000/mt6366/mt6358regulator/ldo-vbif28'
FIXED = '176360ac6aeb229f2d1cd493b5a62bc2cf990a473d4bc279d2269b2d4e1362a1'
DRIVER = '4bf5bdc289869953d4618ca504663af0f60d538960757692d5810ab221920dee'


def fixture(tree, virt, dest, fixed):
    require(digest(tree) == (FIXED if fixed else board_dt.RELAY_MERGED), 'wrong merged tree')
    nodes = board_dt.decode(tree)
    nfc, = re.findall(r'^\t{3}nfc_nxp@28 \{.*?^\t{3}\};', nodes, re.M | re.S)
    bias, = re.findall(r'^\t{5}ldo-vbif28 \{.*?^\t{5}\};', nodes, re.M | re.S)
    for prop, pin in [('irq', 1), ('ven', 44), ('fw-dwnld', 10)]:
        require(cells(tree, NFC, 'nxp,pn544-' + prop) == [0x48, pin, 0], 'unexpected PN553 wiring')
    require(('regulator-always-on;' in bias) == fixed and ('status = "okay";' in nfc) == fixed and
            cells(tree, BIAS, 'regulator-min-microvolt') == cells(tree, BIAS, 'regulator-max-microvolt') == [2800000],
            'unexpected board properties')
    # Route the driver via gpio_to_irq() to an unused virt SPI, never board MMIO.
    nfc = re.sub(r'^\s*interrupt(s|-parent) = .*?;', '', nfc, flags=re.M)
    bias = bias.replace('ldo-vbif28 {', 'ldo-vbif28 { gpio = <0x48 5 0>; enable-active-high;')
    root = board_dt.decode(virt)
    dts = root[:root.rindex('};')] + '''
        io {
            compatible = "x6833b,virt-board-io";
            #address-cells = <1>; #size-cells = <0>;
            gpio-controller; #gpio-cells = <2>; phandle = <0x48>;
            interrupts = <0 102 4>;
    ''' + nfc + '\n};\n' + bias + '\n};\n'
    subprocess.run(['dtc', '-q', '-Idts', '-Odtb', '-o', dest, '-'], input=dts, text=True, check=True)


SETUP = '''set -eu
insmod /board-io.ko
for i in $(seq 1 50); do
    name=$(grep -l '^vbif28$' /sys/class/regulator/*/name || true)
    [ -n "$name" ] && break
    sleep 0.1
done
test -n "$name"
cat "${name%/*}/state"
test "$(cat "${name%/*}/state")" = @STATE@
for cycle in 1 2 3; do
    insmod /nfc_i2c.ko
    test -d /sys/bus/i2c/drivers/nxp,pn544
'''
ACTIVE = '''    dev=$(cat /sys/class/nfc/pn553/dev)
    mknod /dev/pn553 c "${dev%:*}" "${dev#*:}"
    /nfc-test
    rm /dev/pn553
'''
END = '''    rmmod nfc_i2c
    test ! -e /sys/class/nfc/pn553
    echo "BOARD-IO:$cycle"
done
'''


def execute(pair, bundle, stage, probe, virt, busybox, before, after, output):
    output.mkdir()
    mod = probe / 'board-io.ko'
    nfc = stage / 'vendor_boot/lib/modules/nfc_i2c.ko'
    info = json.loads((probe / 'build.json').read_text())
    require(info['source_sha256'] == {'board-io.c': digest(HERE / 'board-io.c')} and
            info['module_sha256'] == {mod.name: digest(mod)} and digest(nfc) == DRIVER, 'wrong test modules')
    versions = read_symvers(bundle / 'vmlinux.symvers')
    for path in (mod, nfc):
        imports, _ = module_versions(path)
        require(imports and all(versions.get(k) == v for k, v in imports.items()), 'wrong CRC: ' + path.name)
    with tempfile.TemporaryDirectory(dir=output) as tmp:
        client = Path(tmp) / 'nfc-test'
        subprocess.run(['aarch64-linux-gnu-gcc', '-static', '-Wall', '-Werror', '-O2', '-o', client,
                        HERE / 'board-nfc-test.c'], check=True)
        for tree, fixed, name in ((before, False, 'control'), (after, True, 'fixed')):
            dtb = Path(tmp) / (name + '.dtb')
            fixture(tree, virt / 'lab.dtb', dtb, fixed)
            script = SETUP.replace('@STATE@', 'enabled' if fixed else 'disabled')
            script += ACTIVE if fixed else '    test ! -e /sys/class/nfc/pn553\n'
            text = guest.run(pair / 'Image', dtb, busybox, script + END,
                             {p.name: p for p in (mod, nfc, client)}, output / (name + '.log'),
                             registers=virt / 'sram.bin', firmware=pair / 'tfa.bin')
            require(re.findall('^BOARD-IO:(.)$', text, re.M) == list('123'), 'missing NFC cycles')
            print(name, 'VBIF28 enabled and NFC transfers' if fixed else 'VBIF28 disabled and no NFC device')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for key in 'pair bundle stage probe virt busybox before after output'.split():
        parser.add_argument(key, type=Path)
    execute(**vars(parser.parse_args()))
