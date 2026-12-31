#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Build TEST22 from the phone-confirmed TEST19, keeping its display and modules."""
import argparse
import json
from pathlib import Path
import struct
import subprocess
import tempfile

from backlight import OVERLAY
import board_dt
from board_io_guest import FIXED
from display_image import TEST19, TEST22, payload_bytes
from drm_image import PAGE, SALT, compress
import fox_kernel
from pair import HERE, REPACK, recovery_files, require, sha

BASE = '8ebd62df4b5bd25ec498b99edd1976f08f0e3ab9951546cb0eacce420de9af5e'
UFDT = '3b5f9bf4e9a426e41ea2d28b6ad5fa2273cc5cc3338800e1227bb47855aaa2fa'


def tree(dt, stock, tools, work):
    size = struct.unpack_from('>I', dt, 4)[0]
    require(sha(dt[64:size]) == board_dt.RELAY_BASE and dt[size:] == bytes(-size % PAGE) and
            sha(stock.read_bytes()) == OVERLAY, 'expected the TEST19 DT table and stock overlay')
    src, dest = work / 'test19.dtb', work / 'base.dtb'
    src.write_bytes(dt[64:size])
    fix = work / 'board-io.dtbo'
    subprocess.run(['dtc', '-@', '-Odtb', '-o', fix, HERE / 'board-io.dts'], check=True)
    subprocess.run(['fdtoverlay', '-i', src, '-o', dest, fix], check=True)
    for name, new_hash in (('base', BASE), ('merged', FIXED), ('ufdt', UFDT)):
        old, new = src, dest
        if name != 'base':
            old, new = work / ('before-' + name + '.dtb'), work / (name + '.dtb')
            for original, result in ((src, old), (dest, new)):
                cmd = [tools / 'ufdt_apply_overlay', original, stock, result] if name == 'ufdt' else [
                    'fdtoverlay', '-i', original, '-o', result, stock]
                subprocess.run(cmd, check=True)
        expected = board_dt.decode(old)
        anchor = '\n\t\t\t\t\tldo-vbif28 {\n'
        device = '\n\t\t\tnfc_nxp@28 {\n\t\t\t\tstatus = "disabled";'
        require(expected.count(anchor) == expected.count(device) == 1, 'unexpected NFC or VBIF28 node')
        expected = expected.replace(anchor, anchor + '\t' * 6 + 'regulator-always-on;\n')
        expected = expected.replace(device, device.replace('disabled', 'okay'))
        require(sha(new.read_bytes()) == new_hash and board_dt.decode(new) == expected and
                board_dt.display_values(new, False) == board_dt.display_values(old, False),
                'unexpected changes in ' + name)
        board_dt.check_bindings(new)
    data = dest.read_bytes()
    total = 64 + len(data)
    require(total == size + 8 and total <= len(dt), 'out of DT padding')
    header = bytearray(dt[:64])
    struct.pack_into('>I', header, 4, total)
    struct.pack_into('>I', header, 32, len(data))
    return bytes(header) + data + bytes(len(dt) - total)


def assemble(test19, stock, tools, output):
    base = test19.read_bytes()
    require(sha(base) == TEST19 and not output.exists() and not output.is_symlink(), 'use TEST19 and a new folder')
    before, tail, platform, dt, table = REPACK['unpack'](base)
    with tempfile.TemporaryDirectory(dir=output.parent) as tmp:
        root = Path(tmp) / 'board'
        root.mkdir()
        transformed = tree(dt, stock, tools, root)
        target = root / 'vendor_boot.img'
        rec = compress(fox_kernel.update(before), tail)
        payload = payload_bytes(base, platform, transformed, table, rec, True)
        target.write_bytes(payload)
        subprocess.run([tools / 'avbtool', 'add_hash_footer', '--image', target, '--partition_name', 'vendor_boot',
                        '--partition_size', str(len(base)), '--hash_algorithm', 'sha256',
                        '--algorithm', 'NONE', '--salt', SALT], check=True)
        subprocess.run([tools / 'avbtool', 'verify_image', '--image', target], check=True)
        image = target.read_bytes()
        after, end, platform2, emitted, table2 = REPACK['unpack'](image)
        require(sha(image) == TEST22 and list(before) == list(after) and len(after) == 4258 and
                after == fox_kernel.update(before) and
                (end, platform2, emitted) == (tail, platform, transformed) and
                REPACK['u'](table2, 108) == len(rec) and len(image) == len(base) == 67108864 and
                image.startswith(payload) and struct.unpack_from('>4sIIQQQ', image, -64) ==
                (b'AVBf', 1, 0, len(payload), len(payload), 512), 'invalid ramdisk or partition layout')
        files, platform_hash = recovery_files(image)
        require((files, platform_hash) == recovery_files(base) and len(files) == 215 and
                len(files['modules.load'].splitlines()) == 186, 'first-stage files changed')
        report = dict(source=TEST19, image_sha256=sha(image), platform=platform_hash, base=BASE,
                      merged=FIXED, ufdt=UFDT, avb='NONE', size=len(image),
                      changed=[n for n in before if before[n] != after[n]])
        (root / 'image.json').write_text(json.dumps(report, indent=2) + '\n')
        root.rename(output)
    print(report)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for key in 'test19 stock tools output'.split():
        parser.add_argument(key, type=Path)
    assemble(**vars(parser.parse_args()))
