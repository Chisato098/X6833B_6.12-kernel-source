#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Repair only TKV in the published E3 pair; preserve its kernel and boot signing.

This fixes an observed first-stage module-load failure, not all physical boot,
storage or authentication issues. No verification, OEM policy or data check is
disabled. A new output directory is required; published images stay untouched.
"""
import argparse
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
PHONE = runpy.run_path(str(HERE / 'phone_candidate.py'))
common, combo = PHONE['common'], PHONE['COMBINED']
PUBLISHED = {
    'boot.img': '6dd012c5bab2d720396d93278cb63ffef2a9d050fe3e0b297245ba23ba66065b',
    'vendor_boot.img': '9ad7d1d7084117d28a6ad0796b36bbe0a3bdbb81ecab9a01c7c530e98c1f8041',
    'Image': '29933aa28f70b02f7f925c7df77f962c02491df83d95137ebc3d2dd93590f089',
    'recovery.cpio': 'dd4dedb85fad6ac95af29d3cf441959490048a60904e57ef8d03b84668e6fc6d',
    'boot-development.avbpubkey': 'e56a93344001e0d67819f844d9d781eb506a0c1f1d295854c4fc5d26a9714c79',
}
PURPOSE = ('E3.1-TKVFix: same NEW 6.12 kernel and 188 modules; TKV LK identity/'
           'reservation compatibility repair. Phone retest required, NOT stable.')
REPLACED = {'lib/modules/tkv.ko', 'e3-stage.sha256', 'e3-mount-purpose'}


def digest(data):
    return hashlib.sha256(data).hexdigest()


def rewrite(original, module):
    rows = list(common.records(original))
    existing = {name: (fields, data, raw) for name, fields, data, raw in rows}
    common.require(len(existing) == len(rows), 'duplicate CPIO entry')
    common.require(REPLACED <= set(existing), 'missing repair input')
    common.require(existing['e3-mount-purpose'][1] == (PHONE['PURPOSE']+'\n').encode(),
                   'expected original E3 purpose, not an already repaired image')
    common.require(module != existing['lib/modules/tkv.ko'][1], 'TKV bytes did not change')
    manifest, seen = [], set()
    for line in existing['e3-stage.sha256'][1].decode('ascii').splitlines():
        sha, path = line.split('  ', 1)
        common.require(path.startswith('/lib/modules/') and path[1:] in existing and
                       Path(path).parent.as_posix() == '/lib/modules' and path not in seen,
                       'unexpected stage manifest path')
        common.require(digest(existing[path[1:]][1]) == sha, 'original stage hash mismatch')
        seen.add(path)
        manifest.append((digest(module) if path == '/lib/modules/tkv.ko' else sha)+'  '+path+'\n')
    common.require(seen == {'/'+name for name in existing if name.startswith('lib/modules/')},
                   'stage manifest does not cover the complete module directory')
    changes = {'lib/modules/tkv.ko': module,
               'e3-stage.sha256': ''.join(manifest).encode(),
               'e3-mount-purpose': (PURPOSE+'\n').encode()}
    result = bytearray()
    for name, fields, data, raw in rows:
        if name in changes:
            common.require(stat.S_ISREG(fields[1]) and fields[4] == 1,
                           'repair target is not a non-hardlinked regular file')
            result.extend(common.entry(name, fields, changes[name]))
        else:
            result.extend(raw)
    result = common.pad(bytes(result), 512)
    after = {name: (fields, data, raw) for name, fields, data, raw in common.records(result)}
    common.require(set(after) == set(existing), 'repair changed the CPIO entry set')
    for name, (fields, data, raw) in after.items():
        old_fields, old_data, old_raw = existing[name]
        common.require(fields[:6] == old_fields[:6] and fields[7:] == old_fields[7:],
                       'repair changed entry metadata')
        common.require(data == changes[name] if name in changes else raw == old_raw,
                       'repair changed an unrelated entry: '+name)
    return result


def build(published, original_stage, module, output, avbtool):
    if output.exists() or output.is_symlink():
        raise ValueError('output must be a new directory')
    baseline = {name: (published/name).read_bytes() for name in PUBLISHED}
    common.require(all(digest(data) == PUBLISHED[name] for name, data in baseline.items()),
                   'expected the pinned, published E3 pair')
    stage, stage_files, image = combo['load_stage'](original_stage)
    common.require(stage['module_files'] == 188 and len(stage['automatic']) == 182 and
                   len(stage['optional']) == 6 and stage['symbol_versions'] == 9037,
                   'expected the complete original E3 stage')
    header, platform, recovery, dtb, table = common.split(baseline['vendor_boot.img'])
    original = common.decode(recovery)
    common.require(original == baseline['recovery.cpio'] and image == baseline['Image'],
                   'published image/CPIO mismatch')
    records = {name: data for name, fields, data, raw in common.records(original)}
    common.require({name: data for name, data in records.items() if name.startswith('lib/modules/')} ==
                   {name: data for name, data in stage_files.items() if name.startswith('lib/modules/')},
                   'published modules differ from pinned original stage')
    cpio = rewrite(original, module.read_bytes())
    files = {name: data for name, fields, data, raw in common.records(cpio)}
    temporary_root = Path('/tmp/opencode')
    with tempfile.TemporaryDirectory(dir=temporary_root if temporary_root.is_dir() else None) as temporary:
        directory = Path(temporary)
        modules = []
        for name in stage['automatic']+stage['optional']:
            path = directory/name
            path.write_bytes(files['lib/modules/'+name])
            current = combo['REPORT']['read_module'](path)
            common.require(current is not None and current.release == stage['release'],
                           'module release mismatch')
            modules.append(current)
        old = combo['REPORT']['read_module'](original_stage/'lib/modules/tkv.ko')
        new = next(m for m in modules if m.path.name == 'tkv.ko')
        common.require((old.vermagic, old.depends, old.aliases, old.firmware, old.softdeps) ==
                       (new.vermagic, new.depends, new.aliases, new.firmware, new.softdeps),
                       'TKV loader metadata changed')
        count, errors = combo['check_versions'](
            modules, combo['read_symvers'](original_stage/'kernel/vmlinux.symvers'))
        common.require(not errors, 'repaired module ABI failure: '+'\n'.join(errors[:30]))
        combo['verify_signatures']([m.path for m in modules if m.path.read_bytes().endswith(combo['SIGNATURE'])],
                                   stage_files['kernel/module-cert.x509'])
    avb = [sys.executable, str(avbtool)]
    for name in ('boot.img', 'vendor_boot.img'):
        subprocess.run(avb+['verify_image', '--image', str(published/name)], check=True)
    blob = subprocess.check_output(['lz4', '-l', '-12', '-cq'], input=cpio)
    nh, nt = bytearray(header), bytearray(table)
    struct.pack_into('<I', nh, 24, len(platform)+len(blob))
    struct.pack_into('<I', nt, 108, len(blob))
    payload = bytes(nh)+common.pad(platform+blob, 4096)+dtb+bytes(nt)
    output.mkdir(parents=True)
    vendor = output/'vendor_boot.img'
    vendor.write_bytes(payload)
    PHONE['add_footer'](vendor, 'vendor_boot', len(baseline['vendor_boot.img']), avb)
    vh, vp, vr, vd, vt = common.split(vendor.read_bytes())
    common.require((vh, vp, vd, vt) == (bytes(nh), platform, dtb, bytes(nt)) and
                   common.decode(vr) == cpio, 'repaired vendor_boot readback mismatch')
    for name in ('boot.img', 'Image', 'boot-development.avbpubkey'):
        (output/name).write_bytes(baseline[name])
    (output/'recovery.cpio').write_bytes(cpio)
    result = json.loads((published/'candidate.json').read_text())
    common.require(result['sha256'] == PUBLISHED, 'published candidate report differs')
    result.update(purpose=PURPOSE, physical_validation=False, oem_authentication_tested=False,
                  matching_crcs=count, parent_image_sha256=PUBLISHED,
                  repair={'module': 'tkv.ko', 'before_sha256': digest(records['lib/modules/tkv.ko']),
                          'after_sha256': digest(module.read_bytes()),
                          'cpio_entries_changed': sorted(REPLACED),
                          'other_187_module_files_byte_identical': True,
                          'kernel_and_signed_boot_byte_identical': True,
                          'dtb_platform_oem_checks_byte_identical': True},
                  sha256={name: digest((output/name).read_bytes()) for name in PUBLISHED})
    (output/'candidate.json').write_text(json.dumps(result, indent=2)+'\n')
    print(f'E3.1 TKV-only candidate: 188 modules, {count} matching CRCs; phone retest required.')
    return result


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('published', 'original_stage', 'module', 'output'):
        parser.add_argument(name, type=Path)
    parser.add_argument('--avbtool', type=Path, required=True)
    args = parser.parse_args()
    build(args.published, args.original_stage, args.module, args.output, args.avbtool)
