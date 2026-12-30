#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Build TEST11 from the exact TEST10 ramdisk and validate with the X6833B stock overlay."""
import argparse
import hashlib
import json
from pathlib import Path
import struct
import subprocess
import tempfile

from drm_image import MODULE, PAGE, SALT, compress, layout, replace_record
from pair import HERE, REPACK, recovery_files, require, sha

TEST10 = '58f5b0122e2145dac403e7249e383d686aa3bfd6fe3e3cba4520363f86256b3e'
OVERLAY = 'd31db27f1dd174a39f728951bd7777658fc598f4b60275592196598fb98c63c3'
BEFORE = 'a3235e1dc107ada4a6b76f4cb40b347871c878a6c9a1ce5d26b2e8dbb48a5756'
AFTER = '900d6fa84f469196ca03439f7731c3ebef3668b7c958371602b3162c4e2e684e'
CHECK = 'cek11'


def restore(tree):
    """Only rename the FDT_BEGIN_NODE and its /__symbols__/mtk_leds target."""
    old = b'mtk-leds\0'
    require(tree.count(old) == 2 and tree.count(b'\0\0\0\1' + old) == 1 and
            tree.count(b'/soc/' + old) == 1 and b'/soc/mtk_leds\0' not in tree,
            'expected a single BSP LED node and its symbol')
    return tree.replace(old, b'mtk_leds\0')


def check_tree(path, node):
    def get(name, key, kind='s'):
        return subprocess.check_output(['fdtget', '-t', kind, path, name, key], text=True).strip()

    label = '/soc/' + node
    led = label + '/backlight'
    pwm = get('/__symbols__', 'disp_pwm')
    require(get('/__symbols__', 'mtk_leds') == label and get(label, 'status') == 'okay' and
            get(label, 'compatible') == 'mediatek,pwm-leds' and
            get(led, 'label') == get(led, 'pwm-names') == 'lcd-backlight' and
            get(led, 'max-brightness', 'u') == get(led, 'max-hw-brightness', 'u') == '4095' and
            pwm == '/soc/disp_pwm0@1100e000' and get(led, 'pwms', 'u') == get(pwm, 'phandle', 'u') + ' 0 39385',
            'wrong X6833B PWM binding')


def check_overlay(before, after, overlay, root):
    require(sha(overlay.read_bytes()) == OVERLAY and sha(before) == BEFORE and sha(after) == AFTER and
            restore(before) == after, 'unexpected base or overlay')
    merged = []
    for node, blob in (('mtk-leds', before), ('mtk_leds', after)):
        src = root / (node + '.dtb')
        dest = root / (node + '-merged.dtb')
        src.write_bytes(blob)
        subprocess.run(['fdtoverlay', '-i', src, '-o', dest, overlay], check=True)
        check_tree(src, node)
        check_tree(dest, node)
        merged.append(dest.read_bytes())
    require(restore(merged[0]) == merged[1], 'stock DTBO changed more than the LED node and symbol')


def add_check(records, script):
    inode = 0x7e0100
    require(CHECK not in records and all(int(h[6:14], 16) != inode for h, _ in records.values()),
            'duplicate diagnostic entry or inode')
    # Plain 0644 file, no init hook. Invoke explicitly with sh /cek11 in recovery.
    return records | {CHECK: replace_record(REPACK['add_header'](CHECK, inode), script)}


def check_footer(base, image, length):
    """Keep TEST10's partition layout, AVB metadata and padding; update just the payload digest."""
    expected = (b'AVBf', 1, 0, length, length, 512)
    require(struct.unpack_from('>4sIIQQQ', base, -64) == expected and len(image) == len(base),
            'unexpected payload or footer layout')
    salt = bytes.fromhex(SALT)
    marker = b'vendor_boot' + salt
    offset = base.index(marker, length, length + 512) + len(marker)
    for blob in (base, image):
        digest = hashlib.sha256(salt)
        digest.update(memoryview(blob)[:length])
        require(blob[offset:offset + 32] == digest.digest(), 'incorrect AVB digest')
    require(base[length:offset] == image[length:offset] and base[offset + 32:] == image[offset + 32:],
            'unexpected vbmeta, padding or footer change')


def validate(base, image, overlay, root):
    require(sha(base) == TEST10 and len(image) == len(base), 'expected the TEST10 image and 64 MiB output')
    before, tail, platform, dt, table = REPACK['unpack'](base)
    after, tail2, platform2, dt2, table2 = REPACK['unpack'](image)
    script = (HERE / CHECK).read_bytes()
    require(list(after) == [*before, CHECK] and after == add_check(before, script) and
            (tail, platform) == (tail2, platform2), 'unexpected ramdisk change')
    end = REPACK['u'](base, 2100)
    require(dt[:64] == dt2[:64] and dt[end:] == dt2[end:] and len(dt) == len(dt2), 'DT table or padding changed')
    check_overlay(dt[64:end], dt2[64:end], overlay, root)
    rec = image[PAGE + len(platform):PAGE + REPACK['u'](image, 24)]
    payload = layout(base, platform, dt2, table, rec)
    require(image.startswith(payload) and REPACK['u'](table2, 108) == len(rec), 'unexpected header or table')
    check_footer(base, image, len(payload))
    modules, platform_hash = recovery_files(image)
    require(len(modules) == 215 and len(set(modules['modules.load'].splitlines())) == 186 and
            modules['modules.load'] == modules['modules.load.recovery'],
            'wrong early module inventory')
    return {'image_sha256': sha(image), 'size': len(image), 'source': TEST10, 'dtb': AFTER,
            'overlay': OVERLAY, 'platform': platform_hash, 'entries': len(after), 'added': CHECK,
            'check_sha256': sha(script), 'drm_sha256': sha(after[MODULE][1]), 'avb': 'NONE'}


def assemble(test10, overlay, avbtool, output):
    require(not output.exists() and not output.is_symlink(), 'use a fresh output directory')
    base = test10.read_bytes()
    require(sha(base) == TEST10, 'wrong TEST10 input')
    records, trailer, platform, dt, table = REPACK['unpack'](base)
    rec = compress(add_check(records, (HERE / CHECK).read_bytes()), trailer)
    del records
    end = REPACK['u'](base, 2100)
    board = dt[:64] + restore(dt[64:end]) + dt[end:]
    with tempfile.TemporaryDirectory(dir=output.parent) as tmp:
        root = Path(tmp) / 'test11'
        root.mkdir()
        image = root / 'vendor_boot.img'
        image.write_bytes(layout(base, platform, board, table, rec))
        subprocess.run([avbtool, 'add_hash_footer', '--image', image, '--partition_name', 'vendor_boot',
                        '--partition_size', str(len(base)), '--hash_algorithm', 'sha256',
                        '--algorithm', 'NONE', '--salt', SALT], check=True)
        subprocess.run([avbtool, 'verify_image', '--image', image], check=True)
        report = validate(base, image.read_bytes(), overlay, Path(tmp))
        (root / 'image.json').write_text(json.dumps(report, indent=2) + '\n')
        root.rename(output)
    print(json.dumps(report, indent=2))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ('test10', 'overlay', 'avbtool', 'output'):
        parser.add_argument(arg, type=Path)
    assemble(**vars(parser.parse_args()))
