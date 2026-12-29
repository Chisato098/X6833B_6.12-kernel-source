#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Build a limited E3-Mount phone-test candidate from the pinned E2 image.

The existing signed boot.img, every kernel module, DTB, OEM binary, policy and
ROM/authentication/storage check are preserved. This is NOT the expanded v3b
module port. Only the already-unsigned vendor_boot recovery fragment is repacked.
No signing or verification settings are changed; an already-unlocked device and
the exact existing E1/E2 boot pair are prerequisites, not actions of this tool.
"""

import argparse
import hashlib
import json
from pathlib import Path
import stat
import struct
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
from repack import PAGE, SALT, decode, entry, pad, records, require, split
from update import replace

BASE_SHA256 = '8cdfc76453fa739d43d8a6b52b13aea7acb58d313941f46f8ad89f73ae5adeaf'
CPIO_SHA256 = 'f7df5f1818904157bae4463fc4b2af1c5bbbc137b53023f7d9470705022cc2aa'
BOOT_SHA256 = '1453369addb1d701dfb27df0476840e66f1ac2bad412d39635fc922691ccc3d0'
PURPOSE = ('E3-Mount: limited read-only phone-test candidate; unchanged E1/E2 '
           'boot and 107 modules. Not the expanded 188-module v3b port.')
CHANGED = {'fox-stage', 'cek', 'init.recovery.service.rc', 'fox-menu'}
ADDED = {'fox-mountns', 'e3-mount-purpose'}


def digest(data):
    return hashlib.sha256(data).hexdigest()


def update_script(name, data):
    text = data.decode()
    if name == 'init.recovery.service.rc':
        text = replace(text, 'service recovery /system/bin/recovery\n',
                       'service recovery /fox-mountns recovery\n')
    elif name == 'fox-stage':
        # This site remains AFTER every original ROM/transport/OEM readiness
        # check and the RAM-backed data view, and BEFORE fstab publication.
        text = replace(text, 'menu=$(timeout 4 /fox-menu "$choice") || menu=\n'
                       '[ "${#menu}" -le 3072 ] || menu=\n',
                       'menu=$(timeout 4 /fox-mountns publish "$choice") || stop_at mountns\n'
                       '[ -n "$menu" ] && [ "${#menu}" -le 3072 ] || stop_at mountns\n')
    elif name == 'cek':
        text = replace(text, "echo 'X6833B OrangeFox E2'\n", '''# ADB remains in init's namespace. Inspect the GUI's actual mounts without
# changing adbd, OEM services, mount propagation or authentication policy.
if [ "${1:-}" != --e3-ns ]; then
    /fox-mountns shell /cek --e3-ns && exit 0
    echo 'namespace=init (GUI unavailable)'
else
    echo 'namespace=GUI'
fi
echo 'X6833B OrangeFox E3-Mount'
''')
        text = replace(text, '|view-state|property|publish)', '|view-state|mountns|property|publish)')
        text = replace(text, '$5=="/mnt/vendor/persist" && $3=="259:2"',
                       '($5=="/mnt/vendor/persist" || $5=="/persist") && $3=="259:2"')
        text = replace(text, 'system_root|product|system_ext|vendor_root|vendor_dlkm|odm_dlkm|metadata_ro|persist_ro|tranfs|tr_',
                       'system_root|product|system_ext|vendor|vendor_root|vendor_dlkm|odm_dlkm|metadata|metadata_ro|persist|persist_ro|tranfs|tr_')
    else:
        raise ValueError('unexpected script: ' + name)
    return text.encode()


def assemble(original, helpers):
    if set(helpers) != {'fox-menu', 'fox-mountns'}:
        raise ValueError('expected exactly the two E3 helpers')
    old = list(records(original))
    existing = {n: (f, d, raw) for n, f, d, raw in old}
    if ADDED.intersection(existing) or not CHANGED.issubset(existing):
        raise ValueError('unexpected baseline entries')
    changes = {n: update_script(n, existing[n][1]) for n in CHANGED - {'fox-menu'}}
    changes.update(helpers)
    changes['e3-mount-purpose'] = (PURPOSE + '\n').encode()
    result = bytearray()
    inode = max(f[0] for _, f, _, _ in old) + 1
    for name, fields, data, raw in old:
        if name == 'TRAILER!!!':
            for added in sorted(ADDED):
                mode = 0o100700 if added == 'fox-mountns' else 0o100644
                result.extend(entry(added, [inode, mode, 0, 0, 1] + [0] * 8, changes[added]))
                inode += 1
        if name in changes:
            if not stat.S_ISREG(fields[1]) or fields[4] != 1:
                raise ValueError('replacement must be a non-hardlinked regular file: ' + name)
            result.extend(entry(name, fields, changes[name]))
        else:
            result.extend(raw)
    result = pad(bytes(result), 512)
    actual = {n: (f, d, raw) for n, f, d, raw in records(result)}
    if set(actual) != set(existing) | ADDED:
        raise ValueError('unexpected candidate entry set')
    unchanged = 0
    for name, (fields, data, raw) in actual.items():
        if name in changes:
            if data != changes[name]:
                raise ValueError('replacement content: ' + name)
            if name in existing:
                before = existing[name][0]
                if fields[:6] != before[:6] or fields[7:] != before[7:]:
                    raise ValueError('replacement metadata: ' + name)
        elif raw != existing[name][2]:
            raise ValueError('unexpected baseline modification: ' + name)
        else:
            unchanged += name != 'TRAILER!!!'
    return result, changes, unchanged


def build(base, boot, tools, output, avbtool):
    if output.exists() or output.is_symlink():
        raise ValueError('output must be a new directory')
    image = base.read_bytes()
    if digest(image) != BASE_SHA256:
        raise ValueError('expected the unchanged pinned E2 vendor_boot image')
    if digest(boot.read_bytes()) != BOOT_SHA256:
        raise ValueError('expected the unchanged paired E1/E2 boot image')
    avb = [sys.executable, str(avbtool)]
    subprocess.run(avb + ['verify_image', '--image', str(base)], check=True)
    header, platform, recovery, dtb, table = split(image)
    original = decode(recovery)
    if digest(original) != CPIO_SHA256:
        raise ValueError('unexpected E2 recovery CPIO')
    helpers = {}
    for name in ('fox-menu', 'fox-mountns'):
        path = tools / name
        if path.is_symlink() or not path.is_file():
            raise ValueError('helper must be a regular file: ' + name)
        data = path.read_bytes()
        if data[:6] != b'\x7fELF\x02\x01' or struct.unpack_from('<H', data, 18)[0] != 183:
            raise ValueError('expected an AArch64 ELF helper: ' + name)
        helpers[name] = data
    cpio, changes, unchanged = assemble(original, helpers)
    before = {n: raw for n, _, _, raw in records(original) if n.endswith('.ko')}
    after = {n: raw for n, _, _, raw in records(cpio) if n.endswith('.ko')}
    if len(before) != 107 or after != before:
        raise ValueError('all 107 original module records must remain byte-identical')
    blob = subprocess.check_output(['lz4', '-l', '-12', '-cq'], input=cpio)
    new_header, new_table = bytearray(header), bytearray(table)
    struct.pack_into('<I', new_header, 24, len(platform) + len(blob))
    struct.pack_into('<I', new_table, 108, len(blob))
    payload = bytes(new_header) + pad(platform + blob, PAGE) + dtb + bytes(new_table)
    # BASE_SHA256 pins an already-unsigned development vendor_boot (NONE,
    # rollback=0, flags=0). Preserve that format; NEVER remove or replace the
    # signature on the signed boot.img, modify vbmeta, or disable verification.
    output.mkdir(parents=True)
    with tempfile.TemporaryDirectory(dir=output) as directory:
        path = Path(directory) / 'vendor_boot.img'
        path.write_bytes(payload)
        subprocess.run(avb + ['add_hash_footer', '--image', str(path),
                             '--partition_name', 'vendor_boot', '--partition_size', str(len(image)),
                             '--hash_algorithm', 'sha256', '--algorithm', 'NONE', '--salt', SALT], check=True)
        subprocess.run(avb + ['verify_image', '--image', str(path)], check=True)
        current = path.read_bytes()
        nh, np, nr, nd, nt = split(current)
        require(nh == new_header and nt == new_table and nd == dtb and np == platform,
                'unexpected non-recovery modification')
        require(decode(nr) == cpio, 'LZ4 round trip')
        path.replace(output / 'vendor_boot.img')
    (output / 'recovery.cpio').write_bytes(cpio)
    report = {'purpose': PURPOSE, 'physical_validation': False,
              'oem_authentication_tested': False, 'expanded_v3b_modules': False,
              'base_vendor_boot_sha256': BASE_SHA256, 'required_boot_sha256': BOOT_SHA256,
              'unchanged_module_records': len(before), 'unchanged_original_records': unchanged,
              'changed': sorted(CHANGED), 'added': sorted(ADDED),
              'helpers_sha256': {n: digest(d) for n, d in helpers.items()},
              'sha256': {'vendor_boot.img': digest(current), 'recovery.cpio': digest(cpio)}}
    (output / 'candidate.json').write_text(json.dumps(report, indent=2) + '\n')
    print(f'E3-Mount candidate: {unchanged} original records and 107 modules byte-identical.')
    print(digest(current), output / 'vendor_boot.img')
    return report


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('base', 'boot', 'tools', 'output'):
        parser.add_argument(name, type=Path)
    parser.add_argument('--avbtool', type=Path, required=True)
    args = parser.parse_args()
    build(args.base, args.boot, args.tools, args.output, args.avbtool)
