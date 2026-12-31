#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Refresh TEST24's AW8622X, recovery checksum and read-only CEK report."""
import argparse
import json
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile

from build import digest
from display_image import TEST24, TEST25, identity, merged_hash, payload_bytes
from drm_image import SALT, SUMS, compress, replace_record
from pair import HERE, REPACK, recovery_files, require, sha
from peripheral_stage import AW, CAL, EARLY, LATE
from stock_guest import PERIPHERALS as LATE_IMAGE, VIDEO_STAGES
from stock_stage import DLKM

PREPARED = 'b69c455bad0c0c109896afe34f86e44ad779e2d461c5f4e5a2f3cf9e41bdc327'


def report(original, stage):
    require(sha(original) == 'f4cb95fff9d2a52baa46d9f670e09c5e7bbe9d9373e487a8e3c22cbf2a047215',
            'expected the TEST24 report')
    script = original.decode().replace('CEK24', 'CEK25').replace('/cek24', '/cek25')
    extra = (HERE / 'cek25-io.sh').read_text()
    for key, name in [('@AW@', AW), ('@CAL@', CAL)]:
        require(extra.count(key) == 1, 'unexpected note template')
        extra = extra.replace(key, identity((stage / (LATE + name)).read_bytes())['note_sha256'])
    end = 'if [ "$mode" = Android ]; then exit 0; fi'
    require(script.count(end) == 1, 'changed Android summary')
    script = script.replace(end, extra + '\n' + end)
    for key, text in [('case "$dlkm" in\n', f'    {LATE_IMAGE}) match=TEST25 ;;\n'),
                      ('            if (lc~/vold|fscrypt|f2fs|sdcard|ufshcd|dm-default-key/) storage++\n',
                       r'''            if (lc~/f2fs|ext4-fs/) fserr++
            if (lc~/mmcblk|sdcard|msdc/) sderr++
            if (lc~/vold|fscrypt|dm-default-key|keymint/) keyerr++
            if (lc~/ufshcd|ufs-mtk|i\/o error/) ufserr++
'''),
                      ('             print "Healthd level=-1/neg-C=" bad_level+0 "/" cold+0\n',
                       '             print "Storage-log: FS=" fserr+0 " SD=" sderr+0 " vold/kunci=" keyerr+0 " UFS/IO=" ufserr+0\n')]:
        require(script.count(key) == 1, 'changed report field: ' + key)
        script = script.replace(key, key + text)
    return script.encode()


def assemble(base, stage, wrapped, avbtool, output):
    source = (base / 'vendor_boot.img').read_bytes()
    tree = base / 'merged.dtb'
    require(sha(source) == TEST24 and digest(tree) == merged_hash(TEST24) and
            digest(stage / 'stages.json') == PREPARED and digest(wrapped / 'vendor_dlkm.img') == LATE_IMAGE,
            'wrong input images or module stage')
    require(not output.exists() and not output.is_symlink(), 'use a new output directory')
    late = DLKM['validate_source'](stage)
    manifest = json.loads((stage / 'stages.json').read_text())
    original, platform_hash = recovery_files(source)
    records, trailer, platform, dt, table = REPACK['unpack'](source)
    driver = (stage / (EARLY + AW)).read_bytes()
    key = 'lib/modules/' + AW
    suffix = ('  /' + key + '\n').encode()
    old = sha(original[AW]).encode() + suffix
    sums = records[SUMS][1]
    require(sums.count(old) == 1 and old in sums.splitlines(keepends=True) and sha(driver) == late[AW],
            'invalid AW checksum')
    changed = records.copy()
    changed[SUMS] = replace_record(records[SUMS][0], sums.replace(old, sha(driver).encode() + suffix))
    changed[key] = replace_record(records[key][0], driver)
    header, prior = changed.pop('cek24')
    script = report(prior, stage)
    require(header.count(b'cek24\0') == 1 and 'cek25' not in changed, 'unexpected report entry')
    changed['cek25'] = replace_record(header.replace(b'cek24\0', b'cek25\0'), script)
    with tempfile.TemporaryDirectory(dir=output.parent) as tmp:
        root = Path(tmp) / 'package'
        root.mkdir()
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
        require(list(after) == list(changed) and after == changed and (end, platform2, dt2) == (trailer, platform, dt)
                and REPACK['u'](table2, 108) == len(rec) and emitted.startswith(payload) and
                len(emitted) == len(source) and struct.unpack_from('>4sIIQQQ', emitted, -64) ==
                (b'AVBf', 1, 0, len(payload), len(payload), 512) and fingerprint == platform_hash and
                actual == original | {AW: driver}, 'unexpected boot layout, DT or module changes')
        new = root / 'stage'
        shutil.copytree(stage, new)
        shutil.copyfile(tree, root / 'merged.dtb')
        (root / 'cek25.sh').write_bytes(script)
        manifest['vendor_boot_sha256'] = sha(emitted)
        record = new / 'stages.json'
        record.write_text(json.dumps(manifest, indent=2) + '\n')
        require(sha(emitted) == TEST25 and digest(record) == VIDEO_STAGES[TEST25, LATE_IMAGE] and
                DLKM['validate_source'](new) == late and
                all(digest(new / path) == h for path, h in manifest['sha256'].items()), 'changed stage')
        result = dict(image_sha256=sha(emitted), stage=digest(record), dlkm=LATE_IMAGE, report=sha(script), avb='NONE')
        (root / 'image.json').write_text(json.dumps(result, indent=2) + '\n')
        root.rename(output)
    print(result)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for key in 'base stage wrapped avbtool output'.split():
        parser.add_argument(key, type=Path)
    assemble(**vars(parser.parse_args()))
