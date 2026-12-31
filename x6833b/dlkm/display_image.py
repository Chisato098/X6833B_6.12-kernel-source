#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Replace the DRM and LED providers in TEST11, retaining OrangeFox and its panel DT."""
import argparse
from io import BytesIO
import json
from pathlib import Path
import struct
import subprocess
import tempfile

from elftools.elf.elffile import ELFFile

from backlight import AFTER, CHECK, OVERLAY, check_tree
from drm_image import DRM, PAGE, SALT, SUMS, compress, layout, replace_record, strip_target
import led_lab
from led_lab import LED
from pair import HERE, NOTE, REPACK, recovery_files, require, sha

TEST11 = '5bf4600d49fe3277a921e92432b5ebf0dee108077036b37c1f5ef776ce3a5960'
PROVIDERS = {DRM: '85e29cc0a61c3af264bef3bc547a87d417de221c90c759f40680f335e741b5d3', LED: led_lab.EARLY}
MERGED = '9f0c9d09604fc349b48f194a25252223cca94937882855c63d7ee0a2eeccc373'
DRM_NOTE = 'f1a7bd10482f61735fc4f970642b6951bb5bc5a751d5aeda609fa1b709edd8f5'
# Stock-stage and peripheral guests are pinned to the same two stripped
# providers. A new display build can be evaluated before revising these pins.
TEST12 = '6a070c20d1bf0d4c83660e5ce589ea03cfa270f7e8cb24658500652fdc5430b0'
TARGETS = {DRM: 'a53a088eb79bb2f03c73768671b306fcb22c1ebcc68e61f9c5edde6f45aae7ec',
           LED: '94e325120d23ec17079ed2a60dbea39e64be55bc911fe36494d8b1ec32b24f58'}


def identity(module):
    elf = ELFFile(BytesIO(module))
    note = elf.get_section_by_name('.note.gnu.build-id').data()
    require(note.startswith(NOTE) and len(note) == len(NOTE) + 20 and
            not elf.get_section_by_name('.debug_info') and not elf.get_section_by_name('.BTF.base'),
            'unexpected module ID or debug sections')
    return {'sha256': sha(module), 'id': note[len(NOTE):].hex(), 'note_sha256': sha(note),
            'btf': sha(elf.get_section_by_name('.BTF').data())}


def diagnostic(script, ids):
    """Retain the optional /cek11 entry point and test its exact live identities."""
    require(script == (HERE / CHECK).read_bytes(), 'unexpected diagnostic source')
    led_hash = ids[LED]['note_sha256']
    identify = f'''provider='?'
case "$(sha256sum /sys/module/leds_mtk/notes/.note.gnu.build-id 2>/dev/null)" in
    '{led_hash}  '*) provider=TEST12 ;;
esac
echo "Recovery: $node BL=$level DRM=$drm LED=$provider"'''
    text = script.decode()
    for old, new in [('TEST11 / OrangeFox', 'TEST12 / OrangeFox'), (DRM_NOTE, ids[DRM]['note_sha256']),
                     ('drm=TEST10', 'drm=TEST12'), ('echo "Recovery: $node BL=$level DRM=$drm"', identify),
                     ('/X6833B HRT:', '/X6833B legacy AAL: received/ {aal++}\n        /X6833B HRT:'),
                     ('print "mode="', 'print "AAL=" aal+0\n             print "mode="')]:
        require(text.count(old) == 1, 'unexpected diagnostic field: ' + old)
        text = text.replace(old, new)
    return text.encode()


def update(records, modules):
    require(modules.keys() == PROVIDERS.keys(), 'expected only board DRM and LED providers')
    result = records.copy()
    manifest = records[SUMS][1]
    for name, original in PROVIDERS.items():
        key = 'lib/modules/' + name
        new = modules[name]
        line = ('  /' + key + '\n').encode()
        entry = original.encode() + line
        require(sha(records[key][1]) == original and new and sha(new) != original and
                manifest.count(line) == 1 and entry in manifest.splitlines(keepends=True),
                'missing, duplicate, unchanged or stale provider: ' + name)
        manifest = manifest.replace(entry, sha(new).encode() + line)
        result[key] = replace_record(records[key][0], new)
    result[SUMS] = replace_record(records[SUMS][0], manifest)
    script = diagnostic(records[CHECK][1], {name: identity(obj) for name, obj in modules.items()})
    result[CHECK] = replace_record(records[CHECK][0], script)
    return result


def validate(base, image, modules, overlay, work):
    require(sha(base) == TEST11 and len(image) == len(base) == 67108864 and
            sha(overlay.read_bytes()) == OVERLAY, 'wrong TEST11, partition capacity or stock overlay')
    before, end, platform, dt, table = REPACK['unpack'](base)
    after, end2, platform2, dt2, table2 = REPACK['unpack'](image)
    require(list(before) == list(after) and len(after) == 4258 and after == update(before, modules) and
            (end, platform, dt) == (end2, platform2, dt2), 'unexpected OrangeFox, platform or DTB changes')
    rec = image[PAGE + len(platform):PAGE + REPACK['u'](image, 24)]
    payload = layout(base, platform, dt, table, rec)
    require(image.startswith(payload) and REPACK['u'](table2, 108) == len(rec) and
            struct.unpack_from('>4sIIQQQ', image, -64) ==
            (b'AVBf', 1, 0, len(payload), len(payload), 512), 'bad table or AVB layout')
    salt = bytes.fromhex(SALT)
    vbmeta = image[len(payload):len(payload) + 512]
    require(vbmeta.startswith(b'AVB0') and vbmeta[28:32] == bytes(4) and
            b'vendor_boot' + salt + bytes.fromhex(sha(salt + payload)) in vbmeta,
            'wrong AVB algorithm, salt or digest')
    tree = dt[64:REPACK['u'](image, 2100)]
    src, dest = work / 'mtk_leds.dtb', work / 'mtk_leds-merged.dtb'
    src.write_bytes(tree)
    subprocess.run(['fdtoverlay', '-i', src, '-o', dest, overlay], check=True)
    require(sha(tree) == AFTER and sha(dest.read_bytes()) == MERGED, 'changed board or merged tree')
    for path in (src, dest):
        check_tree(path, 'mtk_leds')
    files, platform_hash = recovery_files(image)
    order = files['modules.load'].decode().splitlines()
    require(len(files) == 215 and len(order) == len(set(order)) == 186 and
            order.index(LED) < order.index(DRM) < order.index('leds-mtk-pwm.ko') and
            files['modules.load'] == files['modules.load.recovery'], 'early provider order changed')
    return {'image_sha256': sha(image), 'source': TEST11, 'size': len(image), 'avb': 'NONE',
            'payload': len(payload), 'platform': platform_hash, 'dtb': AFTER, 'merged': MERGED,
            'entries': len(after), 'checksums': len(files), 'early': len(order),
            'changed': [key for key in after if after[key] != before[key]],
            'modules': {name: identity(obj) for name, obj in modules.items()}}


def assemble(test11, bundle, drm, leds, overlay, strip, avbtool, output):
    require(not output.exists() and not output.is_symlink(), 'use a fresh output directory')
    base = test11.read_bytes()
    require(sha(base) == TEST11, 'expected original TEST11')
    with tempfile.TemporaryDirectory(dir=output.parent) as tmp:
        root = Path(tmp) / 'test12'
        root.mkdir()
        modules = {DRM: strip_target(bundle, drm, strip, root)}
        led = led_lab.checked(bundle, leds)
        subprocess.run([strip, '--strip-debug', '-o', root / LED, leds / LED], check=True)
        modules[LED] = (root / LED).read_bytes()
        require(led['contract'] == led_lab.verify(bundle, root, 'target') and
                identity(modules[LED])['btf'] == led['split_btf'][LED], 'wrong stripped LED contract')
        records, trailer, platform, dt, table = REPACK['unpack'](base)
        rec = compress(update(records, modules), trailer)
        del records
        image = root / 'vendor_boot.img'
        image.write_bytes(layout(base, platform, dt, table, rec))
        subprocess.run([avbtool, 'add_hash_footer', '--image', image, '--partition_name', 'vendor_boot',
                        '--partition_size', str(len(base)), '--hash_algorithm', 'sha256',
                        '--algorithm', 'NONE', '--salt', SALT], check=True)
        subprocess.run([avbtool, 'verify_image', '--image', image], check=True)
        report = validate(base, image.read_bytes(), modules, overlay, Path(tmp))
        (root / 'image.json').write_text(json.dumps(report, indent=2) + '\n')
        root.rename(output)
    print(json.dumps(report, indent=2))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ('test11', 'bundle', 'drm', 'leds', 'overlay', 'strip', 'avbtool', 'output'):
        parser.add_argument(arg, type=Path)
    assemble(**vars(parser.parse_args()))
