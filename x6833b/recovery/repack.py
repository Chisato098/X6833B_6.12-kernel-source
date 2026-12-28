#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Rebuild only the OrangeFox D recovery fragment, preserving all CPIO metadata."""
import argparse
import hashlib
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

from update import update

BASE = '1d22bd51fbfe4cda1268dec35fe95a7a69031324181ec94824e68b508cb5c3fa'
SALT = '7b2195438b0b87fb86cb7d31dfd63387add120c1eed7058069ca111223cd3fba'
SCRIPTS = ('fox-system', 'fox-vendor', 'fox-stage', 'cek', 'init.custom.rc',
           'first_stage_ramdisk/fstab.mt6789')
ADDED = ('fox-lp', 'fox-menu')
PAGE = 4096


def require(ok, what):
    if not ok:
        raise ValueError(what)


def aligned(n, to):
    return (n + to - 1) // to * to


def pad(data, to):
    return data + bytes(-len(data) % to)


def split(image):
    require(len(image) == 67108864, 'partition size')
    magic, version, page, _, _, length = struct.unpack_from('<8s5I', image)
    require((magic, version, page) == (b'VNDRBOOT', 4, PAGE), 'header')
    size, dt, _, ts, count, item, bc = struct.unpack_from('<IIQIIII', image, 2096)
    require((size, dt, ts, count, item, bc) == (2128, 232284, 216, 2, 108, 0), 'v4 layout')
    d = page + aligned(length, page)
    t = d + aligned(dt, page)
    a, b, c = struct.unpack_from('<III', image, t)
    r, s, typ, name = struct.unpack_from('<III32s', image, t + item)
    require(a == s and not b and c == 1 and a + r == length and typ == 2 and
            name.rstrip(b'\0') == b'recovery', 'fragment order')
    magic, v1, v2, orig, avb, vs = struct.unpack_from('>4sIIQQQ', image, len(image) - 64)
    require((magic, v1, v2, orig, avb, vs) == (b'AVBf', 1, 0, t + page, t + page, 512), 'AVB footer')
    return (image[:page], image[page:page + a], image[page + a:page + length],
            image[d:t], image[t:t + page])


def records(cpio):
    offset = 0
    seen = set()
    while True:
        require(cpio[offset:offset + 6] == b'070701', 'newc magic')
        fields = [int(cpio[offset + i:offset + i + 8], 16) for i in range(6, 110, 8)]
        end = offset + 110 + fields[11]
        start = aligned(end, 4)
        name = cpio[offset + 110:end - 1].decode()
        require(cpio[end - 1] == 0 and name not in seen, 'invalid or duplicate name')
        seen.add(name)
        next_offset = aligned(start + fields[6], 4)
        require(next_offset <= len(cpio), 'truncated data')
        yield name, fields, cpio[start:start + fields[6]], cpio[offset:next_offset]
        offset = next_offset
        if name == 'TRAILER!!!':
            require(not any(cpio[offset:]), 'trailing archive')
            return


def entry(name, fields, data):
    new = fields.copy()
    new[6] = len(data)
    new[11] = len(name.encode()) + 1
    header = b'070701' + b''.join(b'%08x' % n for n in new)
    return pad(header + name.encode() + b'\0', 4) + pad(data, 4)


def rebuild(cpio, tools):
    result = bytearray()
    changes = {}
    for name, fields, data, raw in records(cpio):
        if name in SCRIPTS:
            changes[name] = update(name, data)
        if name == 'fox-view':
            require(fields[1] == 0o100700 and fields[4] == 1, 'helper mode')
            changes[name] = (tools / name).read_bytes()
        if name == 'TRAILER!!!':
            require(fields[0] == 4141, 'entry count')
            for inode, helper in enumerate(ADDED, start=4142):
                changes[helper] = (tools / helper).read_bytes()
                result.extend(entry(helper, [inode, 0o100700, 0, 0, 1] + [0] * 8, changes[helper]))
        result.extend(entry(name, fields, changes[name]) if name in changes else raw)
    require(set(changes) == set(SCRIPTS) | set(ADDED) | {'fox-view'}, 'replacement set')
    return pad(bytes(result), 512), changes


def verify_records(original, current, changes):
    source = iter(records(original))
    total = unchanged = 0
    added = set()
    for name, fields, data, raw in records(current):
        if name in ADDED:
            require(fields[1:5] == [0o100700, 0, 0, 1] and data == changes[name], 'new helper')
            added.add(name)
            continue
        prev, old, _, orig_raw = next(source)
        require(prev == name and fields[:6] == old[:6] and fields[7:] == old[7:], 'metadata: ' + name)
        if name == 'TRAILER!!!':
            require(raw == orig_raw, 'trailer')
            continue
        total += 1
        if name in changes:
            require(data == changes[name], 'content: ' + name)
        else:
            require(raw == orig_raw, 'unexpected modification: ' + name)
            unchanged += 1
    require(next(source, None) is None and total == 4140 and unchanged == 4133 and
            added == set(ADDED), 'record count')
    print(f'newc: {total} original entries, {unchanged} byte-identical, 7 replaced, 2 added')


def decode(blob):
    require(blob[:4] == b'\x02\x21\x4c\x18', 'expected legacy LZ4')
    return subprocess.check_output(['lz4', '-dcq'], input=blob)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('source', type=Path)
    parser.add_argument('tools', type=Path)
    parser.add_argument('output', type=Path)
    parser.add_argument('--avbtool', type=Path, required=True)
    parser.add_argument('--cpio', type=Path)
    args = parser.parse_args()
    require(args.source.resolve() != args.output.resolve(), 'input must remain untouched')
    image = args.source.read_bytes()
    require(hashlib.sha256(image).hexdigest() == BASE, 'wrong input image')
    header, platform, recovery, dtb, table = split(image)
    old = decode(recovery)
    new, changes = rebuild(old, args.tools)
    blob = subprocess.check_output(['lz4', '-l', '-12', '-cq'], input=new)
    length = len(platform) + len(blob)
    new_header, new_table = bytearray(header), bytearray(table)
    struct.pack_into('<I', new_header, 24, length)
    struct.pack_into('<I', new_table, 108, len(blob))
    payload = bytes(new_header) + pad(platform + blob, PAGE) + dtb + bytes(new_table)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=args.output.parent) as temp:
        tmp = Path(temp) / 'vendor_boot.img'
        tmp.write_bytes(payload)
        avb = [sys.executable, str(args.avbtool)]
        subprocess.run(avb + ['add_hash_footer', '--image', tmp, '--partition_name', 'vendor_boot',
                              '--partition_size', str(len(image)), '--hash_algorithm', 'sha256',
                              '--algorithm', 'NONE', '--salt', SALT], check=True)
        subprocess.run(avb + ['verify_image', '--image', tmp], check=True)
        out = tmp.read_bytes()
        nh, np, nr, nd, nt = split(out)
        require(nh == new_header and nt == new_table and nd == dtb and np == platform, 'non-recovery data')
        unpacked = decode(nr)
        require(unpacked == new, 'LZ4 round trip')
        verify_records(old, unpacked, changes)
        if args.cpio:
            require(args.cpio.resolve() not in (args.source.resolve(), args.output.resolve()), 'cpio path')
            args.cpio.write_bytes(unpacked)
        tmp.replace(args.output)
    print('platform, DTB, ramdisk table metadata and header parameters preserved')
    print('recovery bytes:', len(recovery), '->', len(blob))
    print(hashlib.sha256(out).hexdigest(), args.output)


if __name__ == '__main__':
    main()
