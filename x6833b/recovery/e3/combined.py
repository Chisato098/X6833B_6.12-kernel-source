#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Combine verified recovery staging and E3 helpers into a QEMU-only CPIO fixture.

Does not build boot/vendor_boot images, change AVB/DTB, or update E1/E2. The
original OEM scripts, policy, crypto binaries and their CPIO metadata are kept.
"""

import argparse
import gzip
import hashlib
import json
from pathlib import Path
import runpy
import stat
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[1]))
sys.path.insert(0, str(HERE.parent))
from module_abi import SIGNATURE, check_versions, read_symvers, verify_signatures
from repack import entry, pad, records

STAGE = runpy.run_path(str(HERE.parents[1] / 'stage-recovery.py'))
REPORT = STAGE['REPORT']
BASE_SHA256 = 'f7df5f1818904157bae4463fc4b2af1c5bbbc137b53023f7d9470705022cc2aa'
PURPOSE = 'QEMU-only combined kernel/modules/mount fixture. NOT a phone image.'


def digest(data):
    return hashlib.sha256(data).hexdigest()


def load_stage(root):
    report = json.loads((root / 'recovery.json').read_text())
    expected = report['sha256']
    files = {p.relative_to(root).as_posix(): p for folder in ('kernel', 'lib/modules')
             for p in (root / folder).iterdir()}
    if set(expected) != set(files):
        raise ValueError('stage manifest differs from the actual files')
    data = {}
    for name, path in files.items():
        if path.is_symlink() or not path.is_file():
            raise ValueError('stage must contain regular files: ' + name)
        contents = path.read_bytes()
        if digest(contents) != expected[name]:
            raise ValueError('stage hash mismatch: ' + name)
        data[name] = contents
    automatic, optional = report['automatic'], report['optional']
    names = automatic + optional
    if (not names or len(names) != len(set(names)) or
            len(names) != report['module_files'] or
            any(not REPORT['MODULE_NAME'].fullmatch(Path(n).stem) or
                Path(n).name != n or not n.endswith('.ko') for n in names)):
        raise ValueError('invalid or duplicate module lists')
    if {Path(n).name for n in data if n.endswith('.ko')} != set(names):
        raise ValueError('module files differ from load lists')
    if STAGE['ANDROID']['HOLD'].intersection(map(REPORT['module_name'], names)):
        raise ValueError('held module in combined fixture')
    load = ''.join(n + '\n' for n in automatic).encode()
    if any(data['lib/modules/' + n] != load for n in ('modules.load', 'modules.load.recovery')):
        raise ValueError('automatic load metadata differs')
    mods = [REPORT['read_module'](root / 'lib/modules' / n) for n in names]
    if any(m is None or m.release != report['release'] for m in mods):
        raise ValueError('module release differs from stage')
    count, errors = check_versions(mods, read_symvers(root / 'kernel/vmlinux.symvers'))
    if errors or count != report['symbol_versions']:
        raise ValueError('combined fixture ABI failure: ' + '\n'.join(errors[:30]))
    signed = [m.path for m in mods if m.path.read_bytes().endswith(SIGNATURE)]
    verify_signatures(signed, data['kernel/module-cert.x509'])
    image = gzip.decompress(data['kernel/Image.gz'])
    release = data['kernel/kernel.release'].decode().strip()
    if (release != report['release'] or 'x6833b-bsp' not in release or
            image[56:60] != b'ARM\x64' or
            f'Linux version {release} '.encode() not in image):
        raise ValueError('kernel image/release mismatch')
    return report, data, image


def assemble(original, modules, helpers, automatic, optional, release):
    """Only replace module files, the menu and the recovery service executable."""
    if set(helpers) != {'fox-menu', 'fox-mountns'} or any(
            Path(n).parent.as_posix() != 'lib/modules' or
            not REPORT['MODULE_NAME'].fullmatch(Path(n).name) for n in modules):
        raise ValueError('replacement paths outside the fixture allowlist')
    old = list(records(original))
    existing = {n: (f, d, raw) for n, f, d, raw in old}
    if any(n.endswith('.ko') and not n.startswith('lib/modules/') for n in existing):
        raise ValueError('unexpected module directory in baseline')
    service = existing['init.recovery.service.rc'][1]
    command = b'service recovery /system/bin/recovery\n'
    if service.count(command) != 1:
        raise ValueError('unexpected baseline recovery service')
    changes = dict(modules)
    changes['init.recovery.service.rc'] = service.replace(
        command, b'service recovery /fox-mountns recovery\n')
    changes.update(helpers)
    changes['e3-stage.sha256'] = ''.join(
        digest(data) + '  /' + name + '\n' for name, data in sorted(modules.items())).encode()
    changes['e3-automatic.load'] = ''.join(n + '\n' for n in automatic).encode()
    changes['e3-optional.load'] = ''.join(n + '\n' for n in optional).encode()
    changes['e3-kernel.release'] = (release + '\n').encode()
    changes['e3-forbidden.load'] = ''.join(n + '\n' for n in sorted(STAGE['ANDROID']['HOLD'])).encode()
    changes['e3-fixture-purpose'] = (PURPOSE + '\n').encode()
    archive = bytearray()
    pending = set(changes) - set(existing)
    inode = max(f[0] for _, f, _, _ in old) + 1
    unchanged = 0
    for name, fields, data, raw in old:
        if name.startswith('lib/modules/') and name not in modules:
            if not stat.S_ISREG(fields[1]):
                raise ValueError('unexpected non-file module entry: ' + name)
            continue
        if name == 'TRAILER!!!':
            for added in sorted(pending):
                mode = 0o100700 if added == 'fox-mountns' else 0o100644
                archive.extend(entry(added, [inode, mode, 0, 0, 1] + [0] * 8, changes[added]))
                inode += 1
        if name in changes:
            if not stat.S_ISREG(fields[1]) or fields[4] != 1:
                raise ValueError('replacement must be a non-hardlinked regular file: ' + name)
            archive.extend(entry(name, fields, changes[name]))
        else:
            archive.extend(raw)
            unchanged += name != 'TRAILER!!!'
    result = pad(bytes(archive), 512)
    actual = {n: (f, d, raw) for n, f, d, raw in records(result)}
    removed = {n for n in existing if n.startswith('lib/modules/') and n not in modules}
    if set(actual) != (set(existing) - removed) | set(changes):
        raise ValueError('combined archive entry set differs')
    for name, (_, data, raw) in actual.items():
        if name in changes:
            if data != changes[name]:
                raise ValueError('combined archive content differs: ' + name)
        elif raw != existing[name][2]:
            raise ValueError('unexpected baseline change: ' + name)
    return result, unchanged


def build(base, stage, tools, output):
    if output.exists() or output.is_symlink():
        raise ValueError('output must be a new directory')
    original = base.read_bytes()
    if digest(original) != BASE_SHA256:
        raise ValueError('expected the pinned, unchanged E2 recovery CPIO')
    report, files, image = load_stage(stage)
    helpers = {n: (tools / n).read_bytes() for n in ('fox-menu', 'fox-mountns')}
    modules = {n: data for n, data in files.items() if n.startswith('lib/modules/')}
    archive, unchanged = assemble(original, modules, helpers, report['automatic'],
                                  report['optional'], report['release'])
    result = {'purpose': PURPOSE, 'physical_validation': False,
              'base_cpio_sha256': digest(original), 'stage_report_sha256': digest(
                  (stage / 'recovery.json').read_bytes()),
              'release': report['release'], 'module_files': report['module_files'],
              'automatic': len(report['automatic']), 'optional': len(report['optional']),
              'matching_crcs': report['symbol_versions'], 'unchanged_baseline_entries': unchanged,
              'helpers_sha256': {n: digest(d) for n, d in helpers.items()},
              'sha256': {'Image': digest(image), 'recovery.cpio': digest(archive)}}
    output.mkdir(parents=True)
    (output / 'Image').write_bytes(image)
    (output / 'recovery.cpio').write_bytes(archive)
    (output / 'fixture.json').write_text(json.dumps(result, indent=2) + '\n')
    print(f"Combined QEMU fixture: {result['module_files']} modules, "
          f"{result['matching_crcs']} matching CRCs; {unchanged} baseline entries untouched.")
    print(PURPOSE)
    return result


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('base', 'stage', 'tools', 'output'):
        parser.add_argument(name, type=Path)
    args = parser.parse_args()
    build(args.base, args.stage, args.tools, args.output)
