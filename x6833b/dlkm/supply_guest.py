#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the board battery tables with an in-memory gauge on QEMU virt."""
import argparse
import json
from pathlib import Path
import re
import subprocess
import tempfile

import board_dt
from build import HERE, digest, module_versions
from display_image import TEST22, merged_hash
import guest
from pair import IMAGE_SHA, SYM_SHA, require

NAMES = ('mt6358_battery.ko', 'mtk_battery_manager.ko')


def fixture(virt, merged, tree):
    require(digest(merged) == merged_hash(TEST22), 'use the TEST22 merged DT')
    data = board_dt.decode(merged)
    root = board_dt.decode(virt / 'lab.dtb')
    name, = re.findall(r'^\s*model-external-name = ("Infinix X6833B");$', data, re.M)
    node, = re.findall(r'^\t{4}mtk-gauge \{(.*?)^\t{4}\};', data, re.M | re.S)
    # Copy board-specific tables, without any physical resources or live devices.
    props = [line for line in node.splitlines() if '=' in line and line.strip().split()[0] not in
             ('phandle', 'nvmem-cells', 'nvmem-cell-names', 'io-channel-names', 'io-channels', 'bootmode', 'charger')]
    require(len([p for p in props if '-profile-t' in p and '-col' not in p and '-num' not in p]) == 21,
            'wrong gauge table inventory')
    require('model-external-name = ' + name + ';' in root, 'wrong virtual board')
    source = root[:root.rindex('};')] + 'gauge-test {status = "disabled";\n' + '\n'.join(props) + '\n};\n};\n'
    subprocess.run(['dtc', '-q', '-Odtb', '-o', tree], input=source, text=True, check=True)


def execute(pair, virt, merged, stage, base, target, probe, busybox, log):
    files = {}
    require(digest(pair / 'Image') == IMAGE_SHA, 'wrong kernel')
    for folder, mode in ((probe, 'guest'), (base, 'base'), (target, 'target')):
        info = json.loads((folder / 'build.json').read_text())
        require(info['supply'] == mode and info['kernel_symvers'] == SYM_SHA and info['image'] == IMAGE_SHA and
                all(digest(folder / n) == h for n, h in (info['modules'] | info['sources']).items()),
                'wrong supply build: ' + mode)
        for name, checksum in info['sources'].items():
            src = HERE / 'supply' / name
            if not src.exists():
                src = HERE.parent.parent / 'kernel_device_modules-6.12/drivers/power/supply' / name
            require(digest(src) == checksum, 'stale gauge source: ' + name)
    for name in NAMES:
        old = stage / 'vendor_boot/lib/modules' / name
        imports, exports = module_versions(old)
        new, provided = module_versions(target / name)
        require((imports, exports) == module_versions(base / name) and exports == provided == {} and
                imports.items() <= new.items() and new.keys() - imports.keys() ==
                {'of_property_match_string', 'of_device_is_compatible', 'of_root'}, 'unexpected ABI: ' + name)
        files[name] = target / name
    files['gauge_test.ko'] = probe / 'gauge_test.ko'
    files['pmic_lbat_service.ko'] = stage / 'vendor_boot/lib/modules/pmic_lbat_service.ko'
    script = '''set -eu
echo 4 >/proc/sys/kernel/printk
insmod /pmic_lbat_service.ko
insmod /gauge_test.ko
dmesg | grep 'gauge-test:'
echo SUPPLY-TEST
insmod /mt6358_battery.ko
insmod /mtk_battery_manager.ko
test ! -e /sys/class/power_supply/battery
echo SUPPLY-TARGET
'''
    with tempfile.TemporaryDirectory(dir=log.parent) as tmp:
        tree = Path(tmp) / 'guest.dtb'
        fixture(virt, merged, tree)
        text = guest.run(pair / 'Image', tree, busybox, script, files, log,
                         registers=virt / 'sram.bin', firmware=pair / 'tfa.bin')
    require(text.count('SUPPLY-TEST\n') == text.count('SUPPLY-TARGET\n') == 1 and
            text.count('gauge-test: present=') == 4 and 'unexpected IRQ' not in text, 'incomplete power tests')
    print('\n'.join(line for line in text.splitlines() if 'gauge-test:' in line))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for name in 'pair virt merged stage base target probe busybox log'.split():
        parser.add_argument(name, type=Path)
    execute(**vars(parser.parse_args()))
