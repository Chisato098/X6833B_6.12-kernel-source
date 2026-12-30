#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Build, read back and boot-test the X6833B EROFS vendor_dlkm staging tree."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import runpy
import subprocess
import tempfile
import uuid
from guest import run

HERE = Path(__file__).resolve().parent
DLKM = runpy.run_path(str(HERE.parent / 'make-dlkm.py'))
DATA_BYTES = 9074 * 4096


def readback(image, files, tools, root):
    subprocess.run([tools / 'fsck.erofs', '--extract=' + str(root), image], check=True)
    actual = {str(p.relative_to(root)): DLKM['digest'](p) for p in root.rglob('*') if p.is_file()}
    if actual != {'lib/modules/' + n: h for n, h in files.items()}:
        raise ValueError('EROFS file payload or inventory changed')


def build(stage, output, tools, image, dtb, busybox, maximum):
    files = DLKM['validate_source'](stage)
    if maximum <= 0 or maximum % 4096:
        raise ValueError('expected a positive, block-aligned data-area limit')
    with tempfile.TemporaryDirectory(dir=output.parent) as tmp:
        root = Path(tmp).resolve()
        dest = root / 'vendor_dlkm.erofs'
        ctx = root / 'contexts'
        ctx.write_text('/vendor_dlkm(/.*)? ' + DLKM['CONTEXT'] + '\n')
        fsid = uuid.uuid5(uuid.NAMESPACE_URL, 'x6833b:erofs:' + json.dumps(files, sort_keys=True))
        cmd = [tools / 'mkfs.erofs', '-d0', '-T' + DLKM['EPOCH'], '-U' + str(fsid),
               '-L', 'vendor_dlkm', '-b4096', '-zlz4hc,12', '--all-root',
               '--mount-point=/vendor_dlkm', '--file-contexts=' + str(ctx), dest,
               stage / 'vendor_dlkm']
        subprocess.run(cmd, stdout=subprocess.DEVNULL, check=True)
        size = dest.stat().st_size
        if size <= 0 or size % 4096 or size > maximum:
            raise ValueError(f'EROFS {size} bytes exceeds limit or has invalid block geometry')
        readback(dest, files, tools, root / 'extracted')
        sums = root / 'sums'
        sums.write_text(''.join(f'{files[n]}  /vendor_dlkm/lib/modules/{n}\n' for n in sorted(files)))
        checker = root / 'fscheck'
        subprocess.run(['aarch64-linux-gnu-gcc', '-static', '-Os', '-Wall', '-Wextra', '-Werror',
                        HERE / 'fscheck.c', '-o', checker], check=True)
        script = f'''set -e
mknod /dev/loop0 b 7 0
losetup -r /dev/loop0 /test.erofs
mount -t erofs -o ro /dev/loop0 /vendor_dlkm
sha256sum -c /sums
/fscheck {len(files)}
umount /vendor_dlkm
losetup -d /dev/loop0
'''
        text = run(image, dtb, busybox, script, {'test.erofs': dest, 'fscheck': checker, 'sums': sums},
                   output.with_suffix('.mount.log'))
        if f'FS-PASS {len(files)} files' not in text or text.count(': OK\n') != len(files):
            raise ValueError('incomplete guest metadata or checksum results')
        os.link(dest, output)
        print(f'EROFS {size}/{maximum} bytes, {len(files)} files, sha256 {DLKM["digest"](output)}')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ('stage', 'output', 'tools', 'image', 'dtb', 'busybox'):
        parser.add_argument(arg, type=Path)
    parser.add_argument('--maximum', type=int, default=DATA_BYTES)
    build(**vars(parser.parse_args()))
