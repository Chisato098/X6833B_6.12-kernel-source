#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Repack TEST22 with the opt-in MT6358 algorithm and matching manager."""
import argparse
import json
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile

from build import HERE, digest, module_versions
from display_image import TEST22, TEST23, identity, payload_bytes
from drm_image import SALT, SUMS, compress, replace_record
from pair import IMAGE_SHA, REPACK, SYM_SHA, recovery_files, require, sha
from stock_guest import FULL, VIDEO_STAGES
from stock_stage import DLKM

TARGETS = {'mt6358_battery.ko': '9a5e1a26aa66eb6b612d9ee006ffdf6f6784cf4d629043e1191436b55fb8dbc0',
           'mtk_battery_manager.ko': 'afb1e3d812383ff7798fc2586a4b40be084239c761630de90476d393eb1bb8a0'}


def assemble(vendor_boot, stage, target, strip, avbtool, output):
    source = vendor_boot.read_bytes()
    require(sha(source) == TEST22 and digest(stage / 'stages.json') == VIDEO_STAGES[TEST22, FULL],
            'use the original TEST22 image and 212-file late stage')
    require(not output.exists() and not output.is_symlink(), 'use a fresh output directory')
    late = DLKM['validate_source'](stage)
    report = json.loads((target / 'build.json').read_text())
    require(report['supply'] == 'target' and report['image'] == IMAGE_SHA and
            report['kernel_symvers'] == SYM_SHA and report['modules'] == TARGETS,
            'use the tested supply target')
    for n, h in report['sources'].items():
        folder = HERE / 'supply' if n == 'Kbuild' else HERE.parent.parent / 'kernel_device_modules-6.12/drivers/power/supply'
        require(digest(folder / n) == digest(target / n) == h, 'stale power source: ' + n)
    records, trailer, platform, dt, table = REPACK['unpack'](source)
    original, platform_hash = recovery_files(source)
    changed, sums = records.copy(), records[SUMS][1]
    manifest = json.loads((stage / 'stages.json').read_text())
    with tempfile.TemporaryDirectory(dir=output.parent) as tmp:
        root = Path(tmp) / 'package'
        new_stage = root / 'stage'
        shutil.copytree(stage, new_stage)
        for n, h in TARGETS.items():
            key = 'lib/modules/' + n
            path = 'vendor_boot/' + key
            old = sha(records[key][1])
            require(digest(target / n) == h and old == manifest['sha256'][path] and n not in late,
                    'unexpected power module or resident copy: ' + n)
            obj = new_stage / path
            imports, exports = module_versions(obj)
            subprocess.run([strip, '--strip-debug', '-o', obj, target / n], check=True)
            new, provided = module_versions(obj)
            data = obj.read_bytes()
            require(imports.items() <= new.items() and exports == provided == {} and
                    new.keys() - imports.keys() == {'of_root', 'of_device_is_compatible', 'of_property_match_string'} and
                    identity(data)['btf'] == report['split_btf'][n], 'unexpected supply ABI or BTF')
            manifest['symbol_versions'] += len(new) - len(imports)
            manifest['sha256'][path] = sha(data)
            manifest['split_btf'][n] = report['split_btf'][n]
            suffix = ('  /' + key + '\n').encode()
            require(sums.count(suffix) == 1 and old.encode() + suffix in sums.splitlines(keepends=True),
                    'stale recovery checksum')
            sums = sums.replace(old.encode() + suffix, sha(data).encode() + suffix)
            changed[key] = replace_record(records[key][0], data)
        changed[SUMS] = replace_record(records[SUMS][0], sums)
        rec = compress(changed, trailer)
        payload = payload_bytes(source, platform, dt, table, rec, True)
        image = root / 'vendor_boot.img'
        image.write_bytes(payload)
        subprocess.run([avbtool, 'add_hash_footer', '--image', image, '--partition_name', 'vendor_boot',
                        '--partition_size', str(len(source)), '--hash_algorithm', 'sha256',
                        '--algorithm', 'NONE', '--salt', SALT], check=True)
        subprocess.run([avbtool, 'verify_image', '--image', image], check=True)
        emitted = image.read_bytes()
        after, end, platform2, dt2, table2 = REPACK['unpack'](emitted)
        actual, fingerprint = recovery_files(emitted)
        require(list(after) == list(records) and after == changed and (end, platform2, dt2) == (trailer, platform, dt)
                and REPACK['u'](table2, 108) == len(rec) and emitted.startswith(payload) and
                len(emitted) == len(source) and struct.unpack_from('>4sIIQQQ', emitted, -64) ==
                (b'AVBf', 1, 0, len(payload), len(payload), 512) and fingerprint == platform_hash and
                actual.keys() == original.keys() and {n for n in actual if actual[n] != original[n]} == TARGETS.keys(),
                'unexpected changes to the boot layout, scripts or early files')
        manifest['vendor_boot_sha256'] = sha(emitted)
        record = new_stage / 'stages.json'
        record.write_text(json.dumps(manifest, indent=2) + '\n')
        require(sha(emitted) == TEST23 and digest(record) == VIDEO_STAGES[TEST23, FULL] and
                DLKM['validate_source'](new_stage) == late and manifest['symbol_versions'] == 20220 and
                all(digest(new_stage / path) == h for path, h in manifest['sha256'].items()),
                'changed late image or wrong early stage')
        result = dict(image_sha256=sha(emitted), stage=digest(record), changed=list(TARGETS), avb='NONE')
        (root / 'image.json').write_text(json.dumps(result, indent=2) + '\n')
        root.rename(output)
    print(result)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for key in 'vendor_boot stage target strip avbtool output'.split():
        parser.add_argument(key, type=Path)
    assemble(**vars(parser.parse_args()))
