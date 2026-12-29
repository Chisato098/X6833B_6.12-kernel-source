#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Pair the NEW verified v3b kernel/modules with the E3 recovery startup.

Only for controlled recovery tests on the already-unlocked X6833B/HiOS device.
No vbmeta, trust policy, ROM/authentication check or filesystem protection is
changed. The new boot is RSA-signed with an explicitly supplied development key;
that key is NOT claimed to be the device vendor's trusted signing key.
"""

import argparse
import gzip
import hashlib
import json
from pathlib import Path
import runpy
import stat
import struct
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import mount_candidate as common

COMBINED = runpy.run_path(str(HERE / 'combined.py'))
BASE_SHA256 = common.BASE_SHA256
BASE_BOOT_SHA256 = common.BOOT_SHA256
BOOT_SALT = '58f550b93acb60d3edc49173a47bf0ae79b8e71b5da57e66cad60beffbc1cd34'
PURPOSE = 'E3-NewModules: NEW paired v3b kernel and recovery modules; controlled phone test, NOT stable.'
METADATA = {'e3-stage.sha256', 'e3-automatic.load', 'e3-optional.load',
            'e3-forbidden.load', 'e3-kernel.release'}


def digest(data):
    return hashlib.sha256(data).hexdigest()


def split_boot(image):
    common.require(len(image) == 67108864 and image[:8] == b'ANDROID!', 'boot size/magic')
    kernel, ramdisk, _, header = struct.unpack_from('<4I', image, 8)
    common.require(header == 1584 and struct.unpack_from('<I', image, 40)[0] == 4 and
                   struct.unpack_from('<I', image, 1580)[0] == 0, 'boot v4 layout/signature size')
    start = 4096 + ((kernel + 4095) // 4096) * 4096
    end = start + ((ramdisk + 4095) // 4096) * 4096
    magic, major, minor, original, avb, size = struct.unpack_from('>4sIIQQQ', image, len(image)-64)
    common.require((magic, major, minor, original, avb) == (b'AVBf', 1, 0, end, end) and size > 0,
                   'boot footer layout')
    return image[:4096], image[4096:4096+kernel], image[start:start+ramdisk]


def boot_payload(original, kernel):
    header, _, ramdisk = split_boot(original)
    common.require(kernel[:2] == b'\x1f\x8b' and gzip.decompress(kernel)[56:60] == b'ARM\x64',
                   'expected gzip-compressed ARM64 kernel')
    current = bytearray(header)
    struct.pack_into('<I', current, 8, len(kernel))
    return bytes(current) + common.pad(kernel, 4096) + common.pad(ramdisk, 4096)


def assemble(original, modules, helpers, report):
    """Preserve OEM/ROM/storage policy; replace ALL .ko files with the new stage."""
    intermediate, _, _ = common.assemble(original, helpers)
    rows = list(common.records(intermediate))
    changes = dict(modules)
    if any(Path(n).parent.as_posix() != 'lib/modules' or
           not COMBINED['REPORT']['MODULE_NAME'].fullmatch(Path(n).name) for n in modules):
        raise ValueError('module replacement outside flat /lib/modules')
    existing = {n: (f, d, raw) for n, f, d, raw in rows}
    if METADATA.intersection(existing):
        raise ValueError('already modified kernel/module metadata')
    stage = existing['fox-stage'][1].decode()
    stage = common.replace(stage, 'set -o pipefail\n', '''set -o pipefail
[ "$(uname -r)" = "$(cat /e3-kernel.release)" ] || stop_at kernel
sha256sum -c /e3-stage.sha256 >/dev/null || stop_at modules
''')
    changes['fox-stage'] = stage.encode()
    status = existing['cek'][1].replace(b'OrangeFox E3-Mount', b'OrangeFox E3-NewModules')
    changes['cek'] = common.replace(status.decode(), '|view-state|mountns|property|publish)',
                                    '|view-state|mountns|kernel|modules|property|publish)').encode()
    changes['e3-mount-purpose'] = (PURPOSE + '\n').encode()
    changes['e3-stage.sha256'] = ''.join(digest(d) + '  /' + n + '\n'
                                        for n, d in sorted(modules.items())).encode()
    changes['e3-kernel.release'] = (report['release'] + '\n').encode()
    for kind in ('automatic', 'optional'):
        changes['e3-' + kind + '.load'] = ''.join(n + '\n' for n in report[kind]).encode()
    changes['e3-forbidden.load'] = ''.join(n + '\n' for n in sorted(COMBINED['STAGE']['ANDROID']['HOLD'])).encode()
    pending = set(changes) - set(existing)
    result = bytearray()
    inode = max(f[0] for _, f, _, _ in rows) + 1
    for name, fields, data, raw in rows:
        if name.startswith('lib/modules/') and name not in modules:
            common.require(stat.S_ISREG(fields[1]), 'non-file module entry: ' + name)
            continue
        if name == 'TRAILER!!!':
            for added in sorted(pending):
                result.extend(common.entry(added, [inode, 0o100644, 0, 0, 1] + [0]*8, changes[added]))
                inode += 1
        result.extend(common.entry(name, fields, changes[name]) if name in changes else raw)
    result = common.pad(bytes(result), 512)
    before = {n: (f, d, raw) for n, f, d, raw in common.records(original)}
    after = {n: (f, d, raw) for n, f, d, raw in common.records(result)}
    allowed = common.CHANGED | common.ADDED | METADATA | set(modules)
    removed = set(before) - set(after)
    common.require(all(n.startswith('lib/modules/') for n in removed), 'non-module entry removed')
    common.require(set(after) - set(before) <= allowed, 'unexpected new entry')
    unchanged_nonmodules = 0
    for name, (fields, data, raw) in after.items():
        if name in modules:
            common.require(data == modules[name], 'module bytes differ: ' + name)
        elif name in changes:
            common.require(data == changes[name], 'changed bytes differ: ' + name)
        if name in before:
            old = before[name]
            common.require(fields[:6] == old[0][:6] and fields[7:] == old[0][7:], 'entry metadata: ' + name)
            if name not in allowed:
                common.require(raw == old[2], 'unexpected original modification: ' + name)
                unchanged_nonmodules += not name.startswith('lib/modules/') and name != 'TRAILER!!!'
    actual = {n for n in after if n.endswith('.ko')}
    common.require(actual == {n for n in modules if n.endswith('.ko')}, 'unexpected module files')
    return result, unchanged_nonmodules


def add_footer(path, partition, size, avb, key=None):
    args = ['add_hash_footer', '--image', str(path), '--partition_name', partition,
            '--partition_size', str(size), '--hash_algorithm', 'sha256']
    if partition == 'boot':
        args += ['--algorithm', 'SHA256_RSA2048', '--key', str(key), '--salt', BOOT_SALT,
                 '--rollback_index', '1']
    else:
        # Preserve the already-unsigned development vendor_boot E2 format.
        args += ['--algorithm', 'NONE', '--salt', common.SALT]
    subprocess.run(avb + args, check=True)
    subprocess.run(avb + ['verify_image', '--image', str(path)], check=True)


def build(base, boot, stage, tools, output, avbtool, boot_key):
    if output.exists() or output.is_symlink():
        raise ValueError('output must be a new directory')
    original, original_boot = base.read_bytes(), boot.read_bytes()
    common.require(digest(original) == BASE_SHA256, 'expected pinned E2 vendor_boot')
    common.require(digest(original_boot) == BASE_BOOT_SHA256, 'expected pinned E1/E2 boot')
    common.require(boot_key.is_file() and not boot_key.is_symlink(), 'explicit local development signing key required')
    report, files, image = COMBINED['load_stage'](stage)
    common.require(report['module_files'] == 188 and len(report['automatic']) == 182 and
                   len(report['optional']) == 6 and report['symbol_versions'] == 9037,
                   'expected the reviewed 188-module v3b recovery stage')
    avb = [sys.executable, str(avbtool)]
    for path in (base, boot):
        subprocess.run(avb + ['verify_image', '--image', str(path)], check=True)
    header, platform, recovery, dtb, table = common.split(original)
    original_cpio = common.decode(recovery)
    common.require(digest(original_cpio) == common.CPIO_SHA256, 'unexpected E2 recovery CPIO')
    helpers = {n: (tools / n).read_bytes() for n in ('fox-menu', 'fox-mountns')}
    for name, data in helpers.items():
        common.require(data[:6] == b'\x7fELF\x02\x01' and len(data) >= 64 and
                       struct.unpack_from('<H', data, 18)[0] == 183, 'expected ARM64 helper: ' + name)
    modules = {n: d for n, d in files.items() if n.startswith('lib/modules/')}
    cpio, unchanged = assemble(original_cpio, modules, helpers, report)
    blob = subprocess.check_output(['lz4', '-l', '-12', '-cq'], input=cpio)
    nh, nt = bytearray(header), bytearray(table)
    struct.pack_into('<I', nh, 24, len(platform) + len(blob))
    struct.pack_into('<I', nt, 108, len(blob))
    vendor_payload = bytes(nh) + common.pad(platform + blob, 4096) + dtb + bytes(nt)
    payload = boot_payload(original_boot, files['kernel/Image.gz'])
    output.mkdir(parents=True)
    with tempfile.TemporaryDirectory(dir=output) as directory:
        current_boot, vendor = (Path(directory) / n for n in ('boot.img', 'vendor_boot.img'))
        current_boot.write_bytes(payload)
        vendor.write_bytes(vendor_payload)
        add_footer(current_boot, 'boot', len(original_boot), avb, boot_key)
        add_footer(vendor, 'vendor_boot', len(original), avb)
        bh, bk, br = split_boot(current_boot.read_bytes())
        before_header, _, before_ramdisk = split_boot(original_boot)
        common.require(br == before_ramdisk and bk == files['kernel/Image.gz'] and
                       bh[:8] == before_header[:8] and bh[12:] == before_header[12:], 'boot round trip')
        vh, vp, vr, vd, vt = common.split(vendor.read_bytes())
        common.require((vh, vp, vd, vt) == (bytes(nh), platform, dtb, bytes(nt)) and
                       common.decode(vr) == cpio, 'vendor_boot round trip')
        for p in (current_boot, vendor):
            p.replace(output / p.name)
    (output / 'recovery.cpio').write_bytes(cpio)
    (output / 'Image').write_bytes(image)
    subprocess.run(avb + ['extract_public_key', '--key', str(boot_key), '--output',
                         str(output / 'boot-development.avbpubkey')], check=True)
    result = {'purpose': PURPOSE, 'physical_validation': False, 'oem_authentication_tested': False,
              'expanded_v3b_modules': True, 'release': report['release'],
              'base_boot_sha256': BASE_BOOT_SHA256, 'base_vendor_boot_sha256': BASE_SHA256,
              'stage_report_sha256': digest((stage / 'recovery.json').read_bytes()),
              'module_files': report['module_files'], 'automatic': len(report['automatic']),
              'optional': len(report['optional']), 'matching_crcs': report['symbol_versions'],
              'stock_status_counts': report['stock_status_counts'],
              'unchanged_original_nonmodule_records': unchanged,
              'boot_signing': 'SHA256_RSA2048, rollback=1, flags=0; local DEVELOPMENT key, NOT OEM trust',
              'vendor_boot_signing': 'Unchanged E2 development format: NONE, rollback=0, flags=0',
              'sha256': {n: digest((output/n).read_bytes()) for n in
                         ('boot.img', 'vendor_boot.img', 'Image', 'recovery.cpio', 'boot-development.avbpubkey')}}
    (output / 'candidate.json').write_text(json.dumps(result, indent=2) + '\n')
    print(f'NEW E3 pair: {report["module_files"]} modules, {report["symbol_versions"]} CRCs; '
          f'{unchanged} original non-module records untouched.')
    return result


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('base', 'boot', 'stage', 'tools', 'output'):
        parser.add_argument(name, type=Path)
    parser.add_argument('--avbtool', type=Path, required=True)
    parser.add_argument('--boot-key', type=Path, required=True)
    args = parser.parse_args()
    build(args.base, args.boot, args.stage, args.tools, args.output, args.avbtool, args.boot_key)
