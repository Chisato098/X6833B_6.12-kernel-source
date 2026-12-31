#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Make and read back a raw ext4 vendor_dlkm test filesystem, without mounting it."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile
import uuid


BLOCK = 4096
MIB = 1 << 20
EPOCH = '1700000000'
CONTEXT = 'u:object_r:vendor_file:s0'
PREFIX = 'vendor_dlkm/lib/modules/'
METADATA = {'modules.load', 'modules.dep', 'modules.alias', 'modules.softdep'}


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def validate_source(stage):
    """Only package files produced by stage-android.py and covered by its manifest."""
    report = json.loads((stage / 'stages.json').read_text())
    resident = report.get('resident', [])
    modules = report['vendor_dlkm'] + report['insmod'] + report['optional'] + resident
    if (not modules or len(set(modules)) != len(modules) or
            not all(re.fullmatch(r'[a-zA-Z0-9_+.-]+\.ko', n) for n in modules)):
        raise ValueError('invalid module inventory')
    files = {PREFIX + n for n in (set(modules) | METADATA)}
    expected = {k: v for k, v in report['sha256'].items() if k.startswith('vendor_dlkm/')}
    if set(expected) != files:
        raise ValueError('manifest and stage inventory disagree')
    if resident:
        requested = {row['provider'] for row in report['stock'].values() if row['stage'] == 'vendor_boot'}
        if set(resident) != requested or resident != [n for n in report['vendor_boot'] if n in requested]:
            raise ValueError('wrong set or order of resident providers')
        for name in resident:
            key = 'vendor_boot/lib/modules/' + name
            path = stage / key
            if (report['sha256'].get(key) != expected[PREFIX + name] or path.is_symlink() or
                    not path.is_file() or any(parent.is_symlink() for parent in path.parents[:3]) or
                    digest(path) != expected[PREFIX + name]):
                raise ValueError('resident provider differs from first stage: ' + name)
    # Do not follow links to a host directory or include any local firmware.
    for folder, names in [('vendor_dlkm', {'lib'}), ('vendor_dlkm/lib', {'modules'}),
                          (PREFIX, set(modules) | METADATA)]:
        d = stage / folder
        if d.is_symlink() or not d.is_dir() or set(p.name for p in d.iterdir()) != names:
            raise ValueError(f'unexpected directory contents: {folder}')
    for name, checksum in expected.items():
        path = stage / name
        if path.is_symlink() or not path.is_file() or digest(path) != checksum:
            raise ValueError(f'file missing or changed: {name}')
    if (stage / PREFIX / 'modules.load').read_text().splitlines() != report['vendor_dlkm']:
        raise ValueError('automatic load order differs from stages.json')
    return {Path(k).name: v for k, v in expected.items()}


def image_size(sizes, maximum=None):
    # This is a filesystem capacity for a test guest. The real LP size, FEC,
    # AVB footer and vbmeta chain have to be obtained from the active ROM.
    allocated = sum((n + BLOCK - 1) // BLOCK * BLOCK for n in sizes)
    overhead = 2 * MIB + len(sizes) * BLOCK
    size = (allocated + overhead + MIB - 1) // MIB * MIB
    if maximum is not None:
        if not isinstance(maximum, int) or maximum <= 0 or maximum % BLOCK:
            raise ValueError('maximum filesystem bytes must be a positive 4096-byte multiple')
        if size > maximum:
            raise ValueError(f'module filesystem needs {size} bytes, exceeds the supplied '
                             f'{maximum}-byte data-area budget; no output was created')
    return size


def verify(image, files, tmp):
    env = dict(os.environ, LC_ALL='C')
    subprocess.run(['e2fsck', '-fn', image], check=True, env=env)
    info = subprocess.check_output(['dumpe2fs', '-h', image], text=True, env=env,
                                   stderr=subprocess.DEVNULL)
    fields = dict(line.split(':', 1) for line in info.splitlines() if ':' in line)
    if (fields['Filesystem volume name'].strip() != 'vendor_dlkm' or
            fields['Filesystem state'].strip() != 'clean' or int(fields['Block size']) != BLOCK or
            int(fields['Block count']) * BLOCK != image.stat().st_size or
            'has_journal' in fields['Filesystem features'].split()):
        raise ValueError('unexpected filesystem geometry, label, journal or state')
    paths = ['/', '/lib', '/lib/modules'] + ['/lib/modules/' + n for n in sorted(files)]
    out = tmp / 'extracted'
    out.mkdir()
    commands = ''.join('stat ' + p + '\n' for p in paths) + 'rdump /lib/modules extracted\n'
    results = subprocess.run(['debugfs', '-f', '-', image], cwd=tmp, env=env, input=commands,
                             capture_output=True, text=True, check=True)
    records = results.stdout.split('debugfs: stat ')[1:]
    if len(records) != len(paths):
        raise ValueError(f'failed to inspect all inodes: {results.stderr[:300]}')
    for i, (path, record) in enumerate(zip(paths, records)):
        expected = r'Type: directory\s+Mode:\s+0755' if i < 3 else r'Type: regular\s+Mode:\s+0644'
        if (record.splitlines()[0] != path or not re.search(expected, record) or
                not re.search(r'User:\s+0\s+Group:\s+0\b', record) or
                f'security.selinux (26) = "{CONTEXT}\\000"' not in record):
            raise ValueError(f'{path}: unexpected ownership, mode or SELinux label')
    if {p.name: digest(p) for p in (out / 'modules').iterdir()} != files:
        raise ValueError('debugfs readback differs from input')


def build(stage, output, tools, maximum=None):
    files = validate_source(stage)
    source = stage / 'vendor_dlkm'
    size = image_size([(stage / PREFIX / name).stat().st_size for name in files], maximum)
    seed = hashlib.sha256(json.dumps(files, sort_keys=True).encode()).hexdigest()
    fsid = uuid.uuid5(uuid.NAMESPACE_URL, 'x6833b:vendor_dlkm:' + seed)
    env = dict(os.environ, LC_ALL='C', E2FSPROGS_FAKE_TIME=EPOCH, SOURCE_DATE_EPOCH=EPOCH)
    with tempfile.TemporaryDirectory(dir=output.parent) as temp:
        tmp = Path(temp).resolve()
        image = tmp / 'dlkm.ext4'
        ctx = tmp / 'file_contexts'
        ctx.write_text(f'/vendor_dlkm(/.*)? {CONTEXT}\n')
        subprocess.run([tools / 'mke2fs', '-q', '-t', 'ext4', '-F', '-b', str(BLOCK),
                        '-m', '0', '-L', 'vendor_dlkm', '-I', '256', '-N', str(len(files) + 64),
                        '-O', '^has_journal,^orphan_file,^metadata_csum_seed', '-U', str(fsid),
                        '-E', f'hash_seed={uuid.uuid5(fsid, "hash")},lazy_itable_init=0',
                        image, str(size // BLOCK)], check=True, env=env)
        subprocess.run([tools / 'e2fsdroid', '-e', '-T', EPOCH, '-S', ctx, '-a', '/vendor_dlkm',
                        '-f', source, image], check=True, env=env)
        verify(image, files, tmp)
        os.link(image, output)  # New file in the same filesystem, never overwrite an input.
    print(f'Offline ext4 only: {len(files)} files, {size} bytes, SHA-256 {digest(output)}')
    print('No partition size or AVB metadata from a phone. Do not flash.')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('stage', type=Path, help='output directory of stage-android.py')
    parser.add_argument('output', type=Path, help='new regular file for an isolated guest')
    parser.add_argument('--tools', required=True, type=Path,
                        help='prebuilts/kernel-build-tools/linux-x86/bin')
    parser.add_argument('--max-filesystem-bytes', type=int,
                        help='known data-area limit, excluding AVB hashtree/FEC/footer; refuse overflow')
    args = parser.parse_args()
    if args.output.exists() or args.output.is_symlink():
        parser.error('output already exists')
    build(args.stage.resolve(), args.output, args.tools.resolve(), args.max_filesystem_bytes)
