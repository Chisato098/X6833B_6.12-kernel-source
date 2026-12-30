#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Build an isolated TEST10 vendor_boot from the pinned TEST9 and the board DRM target."""
import argparse
import json
from pathlib import Path
import struct
import subprocess
import tempfile

from elftools.elf.elffile import ELFFile

from drm_lab import DRM, TEST9, digest, prepare, verify_build
from pair import HERE, IMAGE_SHA, NOTE, REPACK, SYM_SHA, VENDOR_SHA, recovery_files, require, sha

MODULE = 'lib/modules/' + DRM
SUMS = 'e3-stage.sha256'
SALT = '7b2195438b0b87fb86cb7d31dfd63387add120c1eed7058069ca111223cd3fba'
PAGE = 4096


def replace_record(header, payload):
    """Retain the original newc inode, mode, ownership, timestamps, name and alignment."""
    return header[:54] + b'%08x' % len(payload) + header[62:], payload


def update(records, module):
    require(sha(records[MODULE][1]) == TEST9 and module and sha(module) != TEST9,
            'expected the original TEST9 DRM and a new board build')
    manifest = records[SUMS][1]
    line = ('  /' + MODULE + '\n').encode('ascii')
    old = TEST9.encode('ascii') + line
    require(manifest.count(line) == 1 and old in manifest.splitlines(keepends=True),
            'missing, duplicate or stale DRM checksum')
    manifest = manifest.replace(old, sha(module).encode('ascii') + line)
    result = records.copy()
    for name, data in ((MODULE, module), (SUMS, manifest)):
        result[name] = replace_record(records[name][0], data)
    return result


def compress(records, trailer):
    raw = bytearray()
    for header, data in records.values():
        raw.extend(header)
        raw.extend(data)
        raw.extend(bytes(-len(data) % 4))
    raw.extend(trailer)
    # TEST9 inherited an extra 512-byte block of zeroes from TEST8.
    raw.extend(bytes(-len(raw) % 512 + 512))
    return subprocess.check_output(['lz4', '-l', '-12', '-c'], input=raw)


def layout(base, platform, dt, table, rec):
    """The only variable v4 fields are the two ramdisk lengths. No bootconfig."""
    require(base[:8] == b'VNDRBOOT' and struct.unpack_from('<II', base, 8) == (4, PAGE) and
            struct.unpack_from('<4I', base, 2112) == (216, 2, 108, 0) and
            struct.unpack_from('<3I', table) == (len(platform), 0, 1) and
            struct.unpack_from('<II', table, 112) == (len(platform), 2) and
            table[120:152] == b'recovery'.ljust(32, b'\0'), 'unexpected vendor_boot v4 layout')
    header, entries = bytearray(base[:PAGE]), bytearray(table)
    length = len(platform) + len(rec)
    struct.pack_into('<I', header, 24, length)
    struct.pack_into('<I', entries, 108, len(rec))
    return bytes(header) + platform + rec + bytes(-length % PAGE) + dt + bytes(entries)


def validate_image(base, image, module):
    """Independently re-open the emitted fragments and compare every ramdisk entry."""
    require(sha(base) == VENDOR_SHA and len(base) == len(image) == 67108864, 'wrong TEST9 or capacity')
    before, trailer, platform, dt, table = REPACK['unpack'](base)
    after, trailer2, platform2, dt2, table2 = REPACK['unpack'](image)
    require((platform, dt, trailer) == (platform2, dt2, trailer2) and
            list(before) == list(after) and len(before) == 4257 and after == update(before, module),
            'unexpected ramdisk, platform, DTB or metadata change')
    rec = image[PAGE + len(platform):PAGE + REPACK['u'](image, 24)]
    unsigned = layout(base, platform, dt, table, rec)
    require(image.startswith(unsigned) and REPACK['u'](table2, 108) == len(rec) and
            struct.unpack_from('>4sIIQQQ', image, -64) ==
            (b'AVBf', 1, 0, len(unsigned), len(unsigned), 512), 'invalid output layout or footer')
    # Use the same inventory and supplemental checksum checks as the TEST9 pair.
    modules, platform_hash = recovery_files(image)
    order = modules['modules.load'].decode('ascii').splitlines()
    require(len(order) == len(set(order)) == 186 and DRM in order and
            modules['modules.load'] == modules['modules.load.recovery'], 'wrong load order')
    return {'platform': platform_hash, 'dtb_padded': sha(dt), 'entries': len(after),
            'changed': [n for n in after if after[n] != before[n]], 'early': len(order),
            'checksums': len(modules), 'image_sha256': sha(image), 'size': len(image)}


def strip_target(bundle, target, strip, root):
    meta = json.loads((target / 'build.json').read_text())
    require(meta.get('drm') == 'target' and meta['image'] == IMAGE_SHA and
            meta['kernel_symvers'] == digest(bundle / 'vmlinux.symvers') == SYM_SHA and
            meta['modules'] == {DRM: digest(target / DRM)}, 'use the MT6789 board build')
    with tempfile.TemporaryDirectory(dir=root) as work:
        sources, providers, _ = prepare(HERE.parent.parent, Path(work), 'target')
        sources['ddk.mk'] = Path(work) / 'ddk.mk'
        require(meta['sources'] == {name: digest(src) for name, src in sources.items()} and
                meta['providers'] == {n: digest(bundle / 'modules' / (n + '.ko')) for n in providers},
                'DRM build inputs changed')
    path = root / DRM
    subprocess.run([strip, '--strip-debug', '-o', path, target / DRM], check=True)
    require(meta['contract'] == verify_build(bundle, root, 'target'), 'wrong stripped DRM contract')
    with path.open('rb') as stream:
        elf = ELFFile(stream)
        note = elf.get_section_by_name('.note.gnu.build-id').data()
        require(note.startswith(NOTE) and len(note) == len(NOTE) + 20 and
                not elf.get_section_by_name('.debug_info') and not elf.get_section_by_name('.BTF.base') and
                sha(elf.get_section_by_name('.BTF').data()) == meta['split_btf'][DRM],
                'invalid board build ID or split BTF')
    meta['unstripped'] = meta['modules']
    meta['modules'] = {DRM: digest(path)}
    meta['drm_build_id'] = note[len(NOTE):].hex()
    (root / 'build.json').write_text(json.dumps(meta, indent=2) + '\n')
    return path.read_bytes()


def assemble(test9, bundle, target, strip, avbtool, output):
    require(not output.exists() and not output.is_symlink(), 'use a fresh output directory')
    base = test9.read_bytes()
    require(sha(base) == VENDOR_SHA, 'expected the original phone-tested TEST9 vendor_boot')
    with tempfile.TemporaryDirectory(dir=output.parent) as tmp:
        root = Path(tmp) / 'test10'
        root.mkdir()
        module = strip_target(bundle, target, strip, root)
        records, trailer, platform, dt, table = REPACK['unpack'](base)
        rec = compress(update(records, module), trailer)
        del records
        # avbtool resolves the hash descriptor by partition name in this directory.
        image = root / 'vendor_boot.img'
        image.write_bytes(layout(base, platform, dt, table, rec))
        subprocess.run([avbtool, 'add_hash_footer', '--image', image, '--partition_name', 'vendor_boot',
                        '--partition_size', str(len(base)), '--hash_algorithm', 'sha256',
                        '--algorithm', 'NONE', '--salt', SALT], check=True)
        subprocess.run([avbtool, 'verify_image', '--image', image], check=True)
        report = validate_image(base, image.read_bytes(), module)
        report.update(source=VENDOR_SHA, drm_sha256=sha(module), avb='NONE')
        (root / 'image.json').write_text(json.dumps(report, indent=2) + '\n')
        root.rename(output)
    print(json.dumps(report, indent=2))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ('test9', 'bundle', 'target', 'strip', 'avbtool', 'output'):
        parser.add_argument(arg, type=Path)
    assemble(**vars(parser.parse_args()))
