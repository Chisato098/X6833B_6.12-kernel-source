#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Build a standalone, read-only EROFS lab file with a hashtree and two FEC roots.

The unsigned local footer is not authorization from the ROM's parent vbmeta.
Never change a partition, the ROM descriptors, or the dump supplied by the owner.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile

BLOCK = 4096
CAPACITY = 37847040  # observed end of the AVB image, not the full input dump
DATA_MAX = 37167104


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def parse(info, length, salt):
    def field(name, pattern):
        values = re.findall(r'^\s*' + re.escape(name) + r':\s+(' + pattern + r')\s*$', info, re.M)
        require(len(values) == 1, f'expected a unique AVB field: {name}')
        return values[0]

    def size(name):
        pattern = r'\d+' if name.lower().endswith('offset') else r'\d+ bytes'
        return int(field(name, pattern).split()[0])

    require(field('Partition Name', r'\w+') == 'vendor_dlkm' and field('Algorithm', r'\w+') == 'NONE'
            and field('Hash Algorithm', r'\w+') == 'sha256' and field('Salt', '[0-9a-f]{64}') == salt
            and field('FEC num roots', r'\d+') == '2' and size('Original image size') == length
            and size('Image Size') == length and size('Image size') == CAPACITY
            and size('Data Block Size') == BLOCK and size('Hash Block Size') == BLOCK
            and re.findall(r'^\s*Flags:\s+(\d+)\s*$', info, re.M) == ['0', '0'],
            'unexpected AVB attributes')
    tree, tree_size = size('Tree Offset'), size('Tree Size')
    fec, fec_size = size('FEC offset'), size('FEC size')
    vbmeta, vbmeta_size = size('VBMeta offset'), size('VBMeta size')
    require(tree == length and fec == tree + tree_size and vbmeta == fec + fec_size
            and tree_size > 0 and tree_size % BLOCK == 0 and fec_size > 0 and fec_size % BLOCK == 0
            and vbmeta + vbmeta_size <= CAPACITY - 64, 'inconsistent AVB layout')
    return {'data_size': length, 'tree_offset': tree, 'tree_size': tree_size, 'fec_offset': fec,
            'fec_size': fec_size, 'vbmeta_offset': vbmeta, 'vbmeta_size': vbmeta_size,
            'salt': salt, 'root_digest': field('Root Digest', '[0-9a-f]{64}')}


def verify(image, data, env, work, salt):
    blob = image.read_bytes()
    require(len(blob) == CAPACITY and blob[:len(data)] == data, 'changed EROFS data')
    subprocess.run(['avbtool', 'verify_image', '--image', image], env=env, check=True)
    info = subprocess.check_output(['avbtool', 'info_image', '--image', image], env=env, text=True)
    meta = parse(info, len(data), salt)
    require(struct.unpack_from('>4sIIQQQ', blob, len(blob) - 64) ==
            (b'AVBf', 1, 0, len(data), meta['vbmeta_offset'], meta['vbmeta_size']), 'AVB footer mismatch')
    # Independent userspace dm-verity verification, with the data and tree in
    # the same regular file. Does not activate a device-mapper target.
    subprocess.run(['veritysetup', 'verify', '--no-superblock', '--format=1', '--hash=sha256',
                    '--data-block-size=4096', '--hash-block-size=4096',
                    '--data-blocks=' + str(len(data) // BLOCK), '--hash-offset=' + str(len(data)),
                    '--salt=' + salt, image, image, meta['root_digest']], check=True)
    protected, encoded = work / 'protected', work / 'parity'
    protected.write_bytes(blob[:meta['fec_offset']])
    subprocess.run(['fec', '-e', '-r', '2', '-j', '2', protected, encoded], env=env, check=True,
                   stdout=subprocess.DEVNULL)
    parity = encoded.read_bytes()
    # Android's fec CLI appends its own 4 KiB header; AVB stores just parity.
    require(len(parity) == meta['fec_size'] + BLOCK and
            parity[:-BLOCK] == blob[meta['fec_offset']:meta['vbmeta_offset']], 'FEC mismatch')
    meta.update(sha256=sha(blob), erofs_sha256=sha(data), fec_sha256=sha(parity[:-BLOCK]),
                capacity=CAPACITY, local_footer='NONE', authorized_by_rom=False)
    return meta, info


def build(erofs, tools, output):
    require(not output.exists() and not output.is_symlink(), 'use a new directory')
    data = erofs.read_bytes()
    require(0 < len(data) <= DATA_MAX and len(data) % BLOCK == 0 and
            data[1024:1028] == b'\xe2\xe1\xf5\xe0', 'expected 4 KiB aligned EROFS within stock budget')
    salt = sha(b'x6833b:vendor_dlkm:read-only\0' + data)
    tools = tools.resolve()
    env = dict(os.environ, LC_ALL='C', PATH=str(tools / 'bin') + ':' + os.environ['PATH'],
               LD_LIBRARY_PATH=str(tools / 'lib64'))
    with tempfile.TemporaryDirectory(dir=output.parent) as tmp:
        work = Path(tmp).resolve()
        root = work / 'output'
        root.mkdir()
        image = root / 'vendor_dlkm.img'
        image.write_bytes(data)
        args = ['avbtool', 'add_hashtree_footer', '--partition_name', 'vendor_dlkm',
                '--partition_size', str(CAPACITY), '--algorithm', 'NONE', '--hash_algorithm', 'sha256',
                '--block_size', str(BLOCK), '--fec_num_roots', '2', '--salt', salt]
        maximum = subprocess.check_output([*args, '--calc_max_image_size'], env=env, text=True)
        require(int(maximum.strip()) == DATA_MAX, 'AVB capacity differs from the stock envelope')
        subprocess.run([*args, '--image', image], env=env, check=True)
        meta, info = verify(image, data, env, work, salt)
        (root / 'verified.json').write_text(json.dumps(meta, indent=2) + '\n')
        (root / 'avb.txt').write_text(info)
        root.rename(output)
        print('AVB tree + veritysetup + FEC OK:', meta['sha256'])


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ('erofs', 'tools', 'output'):
        parser.add_argument(arg, type=Path)
    build(**vars(parser.parse_args()))
