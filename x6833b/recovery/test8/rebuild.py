#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Rebuild the pinned TEST8 or TEST9 recovery from local inputs; never flash it."""
from pathlib import Path
import argparse
import hashlib
import json
import struct
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent


def checked(path, digest):
    data = path.read_bytes()
    if hashlib.sha256(data).hexdigest() != digest:
        raise ValueError(f'Unexpected contents of {path}')
    return data


def u(buf, off):
    return struct.unpack_from('<I', buf, off)[0]


def align(n):
    return (n + 4095) & ~4095


def unpack(b):
    off = 4096 + align(u(b, 24))
    table = off + align(u(b, 2100))
    end = 4096 + u(b, table)
    raw = subprocess.check_output(['lz4', '-dc'], input=b[end:end + u(b, table + 108)])
    pos = 0
    files = {}
    while True:
        header = raw[pos:pos + 110]
        if header[:6] != b'070701':
            raise ValueError('Invalid newc header')
        length = int(header[54:62], 16)
        name_end = pos + 110 + int(header[94:102], 16)
        name = raw[pos + 110:name_end - 1].decode()
        start = (name_end + 3) & ~3
        if name == 'TRAILER!!!':
            return files, raw[pos:start], b[4096:end], b[off:table], b[table:table + 4096]
        files[name] = (raw[pos:start], raw[start:start + length])
        pos = (start + length + 3) & ~3


def add_header(name, inode):
    mode = 0o100555 if name.endswith('.sh') else 0o100644
    fields = [inode, mode, 0, 0, 1, 0, 0, 0, 0, 0, 0, len(name) + 1, 0]
    header = b'070701' + ''.join('%08x' % i for i in fields).encode() + name.encode() + b'\0'
    return header + bytes(-len(header) % 4)


def update_listener(stage):
    # Trustonic 510 FSD2 reports the STH2 listener before Daemon running.
    legacy = b'/^Start listening to secure world( |$)/'
    supported = b'/^(Start listening to secure world|run: Start listening for request from STH2)( |$)/'
    if stage.count(legacy) != 1:
        raise ValueError('Unexpected MobiCore readiness check')
    return stage.replace(legacy, supported)


def ramdisk(files, trailer, args, pins):
    for name, inode in pins['extra'].items():
        files[name] = (add_header(name, inode), b'')
    data = {name: entry[1] for name, entry in files.items()}
    for name, digest in pins['modules'].items():
        data['lib/modules/' + name] = checked(args.modules / name, digest)
    for name in pins['extra']:
        if not name.endswith('.ko'):
            data[name] = (HERE / Path(name).name).read_bytes()
    data['first_stage_ramdisk/fstab.mt6789'] = checked(args.fstab, pins['fstab'])
    for key in ('modules.alias', 'modules.dep'):
        data['lib/modules/' + key] += (HERE / (key + '.append')).read_bytes()
    for key in ('lib/modules/modules.load', 'lib/modules/modules.load.recovery'):
        lines = data[key].decode().splitlines()
        lines.insert(lines.index('charger_class.ko') + 1, 'rt9471.ko')
        lines.extend(['aw862xx_haptic.ko', 'tran_expand_key.ko', 'mtk_gpueb.ko'])
        data[key] = ''.join(line + '\n' for line in lines).encode()
    names = {line.split()[1].lstrip('/') for line in data['e3-stage.sha256'].decode().splitlines()}
    names.update(n for n in data if n.startswith('lib/modules/') and n.endswith('.ko'))
    data['e3-stage.sha256'] = ''.join(
        hashlib.sha256(data[n]).hexdigest() + '  /' + n + '\n' for n in sorted(names)
    ).encode()
    for key in ('fox-system', 'fox-vendor'):
        for before, after in [
            (b'a7a56243de85fd3eb97da028bcb987c7c0dca8d6', b'79ccd7a1bd7024a859a16a5a68693f6c9b298723'),
            (b'/sys/module/mtk_mmc_mt6789_sd/notes/', b'/sys/module/mtk_mmc/notes/'),
            (b'04fc1c1dbbe955122fba6830f6704f178fb218c6', b'349e85047c4641090aaa25a00a2994927c989e93'),
        ]:
            if data[key].count(before) != 1:
                raise ValueError(key)
            data[key] = data[key].replace(before, after)
    if args.test9:
        data['fox-stage'] = update_listener(data['fox-stage'])
    raw = bytearray()
    for name, (header, _) in files.items():
        payload = data[name]
        raw.extend(header[:54] + b'%08x' % len(payload) + header[62:])
        raw.extend(payload)
        raw.extend(bytes(-len(payload) % 4))
    raw.extend(trailer)
    raw.extend(bytes(-len(raw) % 512))
    if args.test9:
        # Preserve the trailing newc padding inherited from repacking TEST8.
        raw.extend(bytes(512))
    return subprocess.check_output(['lz4', '-l', '-12', '-c'], input=raw)


def build(args, root):
    pins = json.loads((HERE / 'inputs.json').read_text())
    if args.test9:
        pins['extra']['test9-check.sh'] = 8257537
        pins['result'] = 'e431b3cdcef11b0bf2ca5ffd4a8811f368768e58456aa923f437bb449c1e421d'
    base = checked(args.base, pins['base'])
    files, trailer, first, dt, table = unpack(base)
    (root / 'base.dtb').write_bytes(dt[64:u(base, 2100)])
    (root / 'stock-0-0.dtb').write_bytes(checked(args.overlay, pins['overlay']))
    subprocess.run(['python3', HERE / 'board.py', root], check=True)
    blob = (root / 'test5.dtb').read_bytes()
    tree = bytearray(dt[:64] + blob)
    struct.pack_into('>I', tree, 4, len(tree))
    struct.pack_into('>I', tree, 32, len(blob))
    rec = ramdisk(files, trailer, args, pins)
    header, table = bytearray(base[:4096]), bytearray(table)
    struct.pack_into('<I', header, 24, len(first) + len(rec))
    struct.pack_into('<I', header, 2100, len(tree))
    struct.pack_into('<I', table, 108, len(rec))
    image = root / 'vendor_boot.img'
    image.write_bytes(header + first + rec + bytes(-(len(first) + len(rec)) % 4096)
                      + tree + bytes(-len(tree) % 4096) + table)
    subprocess.run([args.avbtool, 'add_hash_footer', '--image', image,
                    '--partition_name', 'vendor_boot', '--partition_size', str(len(base)),
                    '--hash_algorithm', 'sha256', '--algorithm', 'NONE', '--salt',
                    '7b2195438b0b87fb86cb7d31dfd63387add120c1eed7058069ca111223cd3fba'], check=True)
    subprocess.run([args.avbtool, 'verify_image', '--image', image], check=True)
    verified = checked(image, pins['result'])
    with args.output.open('xb') as output:
        output.write(verified)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ('base', 'overlay', 'modules', 'fstab', 'output'):
        parser.add_argument(key, type=Path)
    parser.add_argument('--test9', action='store_true', help='Build the phone-tested TEST9 image')
    parser.add_argument('--avbtool', default='avbtool')
    with tempfile.TemporaryDirectory() as directory:
        build(parser.parse_args(), Path(directory))
