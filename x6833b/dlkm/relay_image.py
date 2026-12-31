#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Build a TEST23 derivative with only the relay brightness fix and /cek24."""
import argparse
import json
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile

import cek24
from build import digest, module_versions
from display_image import RELEASES, TEST22, TEST23, TEST24, identity, merged_hash, payload_bytes
from drm_image import DRM, SALT, SUMS, compress, replace_record, strip_target
from pair import REPACK, recovery_files, require, sha
from stock_guest import FULL, VIDEO_STAGES
from stock_stage import DLKM

DRIVER = RELEASES[TEST24][DRM]
KEY = 'lib/modules/' + DRM


def update(records, driver, script):
    old = sha(records[KEY][1])
    manifest = records[SUMS][1]
    suffix = ('  /' + KEY + '\n').encode()
    require(sha(driver) == DRIVER and manifest.count(suffix) == 1 and
            old.encode() + suffix in manifest.splitlines(keepends=True), 'invalid DRM or checksum')
    inode = 0x7e0101
    require('cek24' not in records and all(int(h[6:14], 16) != inode for h, _ in records.values()),
            'duplicate report entry')
    changed = records.copy()
    changed[KEY] = replace_record(records[KEY][0], driver)
    changed[SUMS] = replace_record(records[SUMS][0], manifest.replace(old.encode() + suffix, DRIVER.encode() + suffix))
    changed['cek24'] = replace_record(REPACK['add_header']('cek24', inode), script)
    return changed


def assemble(test22, test23, bundle, target, strip, avbtool, output):
    source = (test23 / 'vendor_boot.img').read_bytes()
    stage = test23 / 'stage'
    tree = test22 / 'merged.dtb'
    require(sha(source) == TEST23 and digest(stage / 'stages.json') == VIDEO_STAGES[TEST23, FULL] and
            digest(tree) == merged_hash(TEST23) and digest(test22 / 'vendor_boot.img') == TEST22,
            'expected TEST22 tree and TEST23 gauge pair')
    require(not output.exists() and not output.is_symlink(), 'use a fresh output')
    original, platform_hash = recovery_files(source)
    records, end, platform, dt, table = REPACK['unpack'](source)
    late = DLKM['validate_source'](stage)
    manifest = json.loads((stage / 'stages.json').read_text())
    path = 'vendor_boot/' + KEY
    require(DRM not in late and digest(stage / path) == sha(original[DRM]) == manifest['sha256'][path],
            'stale early module or resident copy')
    with tempfile.TemporaryDirectory(dir=output.parent) as tmp:
        root = Path(tmp) / 'package'
        root.mkdir()
        driver = strip_target(bundle, target, strip, root)
        require(module_versions(root / DRM) == module_versions(stage / path), 'changed DRM ABI')
        manifest['display'][DRM] = identity(driver)
        manifest['sha256'][path] = sha(driver)
        script = cek24.build((test22 / 'vendor_boot.img').read_bytes(), identity(driver)['note_sha256'])
        (root / 'cek24.sh').write_bytes(script)
        changed = update(records, driver, script)
        rec = compress(changed, end)
        payload = payload_bytes(source, platform, dt, table, rec, True)
        image = root / 'vendor_boot.img'
        image.write_bytes(payload)
        subprocess.run([avbtool, 'add_hash_footer', '--image', image, '--partition_name', 'vendor_boot',
                        '--partition_size', str(len(source)), '--hash_algorithm', 'sha256',
                        '--algorithm', 'NONE', '--salt', SALT], check=True)
        subprocess.run([avbtool, 'verify_image', '--image', image], check=True)
        emitted = image.read_bytes()
        after, end2, platform2, dt2, table2 = REPACK['unpack'](emitted)
        actual, fingerprint = recovery_files(emitted)
        require(list(after) == list(changed) and after == changed and (end, platform, dt) == (end2, platform2, dt2)
                and REPACK['u'](table2, 108) == len(rec) and emitted.startswith(payload) and
                len(emitted) == len(source) and struct.unpack_from('>4sIIQQQ', emitted, -64) ==
                (b'AVBf', 1, 0, len(payload), len(payload), 512) and fingerprint == platform_hash and
                actual == original | {DRM: driver}, 'unexpected boot layout, DT or module changes')
        new = root / 'stage'
        shutil.copytree(stage, new)
        shutil.copyfile(tree, root / 'merged.dtb')
        (new / path).write_bytes(driver)
        manifest['vendor_boot_sha256'] = sha(emitted)
        record = new / 'stages.json'
        record.write_text(json.dumps(manifest, indent=2) + '\n')
        require(sha(emitted) == TEST24 and digest(record) == VIDEO_STAGES[TEST24, FULL] and
                DLKM['validate_source'](new) == late and
                all(digest(new / key) == h for key, h in manifest['sha256'].items()), 'changed stage')
        result = dict(image_sha256=sha(emitted), stage=digest(record), driver=DRIVER, report=sha(script), avb='NONE')
        (root / 'image.json').write_text(json.dumps(result, indent=2) + '\n')
        root.rename(output)
    print(result)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for key in 'test22 test23 bundle target strip avbtool output'.split():
        parser.add_argument(key, type=Path)
    assemble(**vars(parser.parse_args()))
