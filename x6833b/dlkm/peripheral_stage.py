#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Rebuild the resident AW8622X pair and the late X6833B EEPROM reader."""
import argparse
import json
from pathlib import Path
import shutil
import subprocess
import tempfile

import aw_guest
import cal_guest
from build import digest, module_versions, peripheral_sources, read_symvers
from display_image import TEST24, identity
from pair import HERE, IMAGE_SHA, SYM_SHA, require
from stock_guest import FULL, VIDEO_STAGES
from stock_stage import DLKM, REPORT

AW = 'aw862xx_haptic.ko'
CAL = 'camera_eeprom.ko'
EARLY = 'vendor_boot/lib/modules/'
LATE = DLKM['PREFIX']


def build(stage, bundle, haptic, cal, strip, output):
    require(not output.exists() and not output.is_symlink(), 'use a new directory')
    require(digest(stage / 'stages.json') == VIDEO_STAGES[TEST24, FULL] and
            digest(bundle / 'vmlinux.symvers') == SYM_SHA, 'expected TEST24 and BSP exports')
    manifest = json.loads((stage / 'stages.json').read_text())
    files = DLKM['validate_source'](stage)
    versions = read_symvers(bundle / 'vmlinux.symvers')
    require(AW in manifest['resident'] and CAL in manifest['vendor_dlkm'] and files[AW] == aw_guest.BASE,
            'wrong peripheral stages')
    with tempfile.TemporaryDirectory(dir=output.parent) as tmp:
        new = Path(tmp) / 'stage'
        shutil.copytree(stage, new)
        for mode, folder, n, checksum in [('haptic', haptic, AW, aw_guest.TARGET), ('cal', cal, CAL, cal_guest.TARGET)]:
            meta = json.loads((folder / 'build.json').read_text())
            sources = peripheral_sources(HERE.parent.parent, mode)[0]
            require(meta['peripheral'] == mode and meta['image'] == IMAGE_SHA and meta['kernel_symvers'] == SYM_SHA
                    and meta['modules'] == {n: checksum} and digest(folder / n) == checksum
                    and meta['sources'] == {k: digest(p) for k, p in sources.items()} and
                    all(digest(folder / key) == value for key, value in meta['sources'].items()), 'stale ' + mode)
            obj = new / (LATE + n)
            before = REPORT['read_module'](obj)
            imports, exports = module_versions(obj)
            subprocess.run([strip, '--strip-debug', '-o', obj, folder / n], check=True)
            obj.chmod(0o644)
            after = REPORT['read_module'](obj)
            current, provided = module_versions(obj)
            driver = identity(obj.read_bytes())
            require(not after.depends and not exports and not provided and before.aliases == after.aliases and
                    driver['btf'] == meta['split_btf'][n] and all(versions.get(k) == v for k, v in current.items()),
                    'changed ABI, aliases or BTF for ' + n)
            manifest['symbol_versions'] += len(current) - len(imports)
            manifest['split_btf'][n] = driver['btf']
            manifest['sha256'][LATE + n] = driver['sha256']
            if n == AW:
                require(not before.depends and imports.items() <= current.items(), 'wrong AW dependencies')
                shutil.copyfile(obj, new / (EARLY + n))
                manifest['sha256'][EARLY + n] = driver['sha256']
            else:
                require(list(before.depends) == ['imgsensor_isp6s'] and 'gc08a8_read_region' in imports,
                        'unexpected old EEPROM dependency')
        # GC08A8 OTP is not used by any of the board's three EEPROM sensor IDs.
        dep = new / (LATE + 'modules.dep')
        row = '/vendor_dlkm/lib/modules/' + CAL + ':'
        old = row + ' /vendor_dlkm/lib/modules/imgsensor_isp6s.ko\n'
        data = dep.read_text()
        require(data.splitlines(keepends=True).count(old) == 1, 'unexpected EEPROM metadata')
        dep.write_text(data.replace(old, row + '\n'))
        manifest['sha256'][LATE + 'modules.dep'] = digest(dep)
        # This intermediate directory can only be used for EROFS creation.
        # The final vendor_boot embeds the digest of that filesystem's wrapped image.
        manifest.pop('vendor_boot_sha256')
        (new / 'stages.json').write_text(json.dumps(manifest, indent=2) + '\n')
        late = DLKM['validate_source'](new)
        require(late.keys() == files.keys() and {n for n in late if late[n] != files[n]} == {AW, CAL, 'modules.dep'}
                and manifest['symbol_versions'] == 20225 and
                all(digest(new / path) == h for path, h in manifest['sha256'].items()), 'unexpected stage changes')
        new.rename(output)
    print(digest(output / 'stages.json'), {n: late[n] for n in (AW, CAL, 'modules.dep')})


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for name in 'stage bundle haptic cal strip output'.split():
        parser.add_argument(name, type=Path)
    build(**vars(parser.parse_args()))
