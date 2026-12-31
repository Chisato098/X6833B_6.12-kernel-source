#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Build display trials from TEST11, preserving the panel and first-stage module order."""
import argparse
from io import BytesIO
import json
from pathlib import Path
import struct
import subprocess
import tempfile

from elftools.elf.elffile import ELFFile

from backlight import AFTER, CHECK, OVERLAY, check_tree
import board_dt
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
TEST13 = 'ff3dec468eb58b775485f6bd546093b10d2d3829d3ef0eb844ed5efe7f90258f'
TEST14 = 'c69d40720d9a680c8af3e147512da0e69643ad89bc54b389416bfd9e1a468814'
TEST15 = '9f3867ff127d5f1a1418fb415c42d56ccadbe71b0346937d835e448392e487a8'
TEST17 = '74c72b344f077bcbf914a0c04af1a454d6ccf69a482dc8b3c87362eaa9b852e5'
TEST19 = 'c1db6889af5ca6ab9d8f52edbe6d05398a84a47a668ee3ab3eed91db3e6bec92'
TEST21 = 'eef9ec0c7e0c096d87b0d8838d20a7e3b393943b406f33880cc0335895a93107'
TEST22 = 'ffd0e3eb94f0cae532340b94c2bc75047ca4d86801770a12ccca08a97bc857de'
TEST23 = 'cc46aa4d6e0d3ea1db011ac14ee5c5ae14ef2fa10715d8fc61289c185720ca70'
TEST24 = 'd53effba439b6687b2b0259109c6685237f514e3c2a6b690d6b10d28e006454a'
TEST25 = 'a55496f9d313edfc75bf4c5d3ff60d47ea0a5a2998b84c0df5d2ee98e9ded1dd'
AFBC_RELEASES = (TEST17, TEST19, TEST21, TEST22, TEST23, TEST24, TEST25)
TARGETS = {DRM: 'd9bbe4283efb1435fe44a98432d90cfc289f3c0a4aabf0951e75fc0fa986c421',
           LED: '94e325120d23ec17079ed2a60dbea39e64be55bc911fe36494d8b1ec32b24f58'}
ATOMIC = TARGETS | {DRM: 'fdae1863312de863c3eb3f64bf67efd0840598d83342adb884bde7524c6134b8'}
AFBC = TARGETS | {DRM: '588e5c0e095ce4074390f53d643db8af2d34cfe05e829a40b52970dc0ce46a37'}
RELEASES = {TEST13: TARGETS, TEST14: TARGETS, TEST15: ATOMIC, **dict.fromkeys(AFBC_RELEASES, AFBC)}
RELEASES[TEST24] = AFBC | {DRM: 'c61391c56ba7ef928799fa9126ae6f55a3b1dd60b813937f01f4b8e798cd09bf'}
RELEASES[TEST25] = RELEASES[TEST24]


def merged_hash(release):
    require(release in RELEASES, 'unknown display release')
    return {TEST13: MERGED, TEST19: board_dt.RELAY_MERGED,
            TEST21: board_dt.ICC_MERGED, TEST22: board_dt.IO_MERGED,
            TEST23: board_dt.IO_MERGED, TEST24: board_dt.IO_MERGED,
            TEST25: board_dt.IO_MERGED}.get(release, board_dt.MERGED)


def relay_table(table, overlay, work):
    size = struct.unpack_from('>I', table, 4)[0]
    src = work / 'test17.dtb'
    src.write_bytes(table[64:size])
    return table[:64] + board_dt.relay(src, overlay, work) + table[size:]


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
    for old, new in [('TEST11 / OrangeFox', 'TEST13 / OrangeFox'), (DRM_NOTE, ids[DRM]['note_sha256']),
                     ('drm=TEST10', 'drm=TEST13'), ('echo "Recovery: $node BL=$level DRM=$drm"', identify),
                     ('/X6833B HRT:', '/X6833B legacy AAL: received/ {aal++}\n        /X6833B HRT:'),
                     ('print "mode="', 'print "AAL=" aal+0\n             print "mode="')]:
        require(text.count(old) == 1, 'unexpected diagnostic field: ' + old)
        text = text.replace(old, new)
    return text.encode()


def update(records, modules, orangefox=False):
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
    if orangefox:
        import fox_report
        import fox_stage
        hashes = {n: sha(data) for n, data in modules.items()}
        require(hashes in (TARGETS, ATOMIC, AFBC), 'unverified OrangeFox display providers')
        header, stage = records['fox-stage']
        result['fox-stage'] = replace_record(header, fox_stage.update(stage))
        script = fox_report.update(script, atomic=hashes in (ATOMIC, AFBC), afbc=hashes == AFBC)
    else:
        require(sha(modules[DRM]) not in (ATOMIC[DRM], AFBC[DRM]), 'TEST15/17 require --orangefox')
    result[CHECK] = replace_record(records[CHECK][0], script)
    return result


def payload_bytes(base, platform, dt, table, rec, orangefox):
    if orangefox:
        # The DT table grows within its old padding. Update its raw size in
        # the v4 header, without moving the ramdisk table or changing alignment.
        header = bytearray(base[:PAGE])
        struct.pack_into('<I', header, 2100, struct.unpack_from('>I', dt, 4)[0])
        base = bytes(header)
    return layout(base, platform, dt, table, rec)


def validate(base, image, modules, overlay, work, orangefox=False):
    require(sha(base) == TEST11 and len(image) == len(base) == 67108864 and
            sha(overlay.read_bytes()) == OVERLAY, 'wrong TEST11, partition capacity or stock overlay')
    before, end, platform, dt, table = REPACK['unpack'](base)
    after, end2, platform2, dt2, table2 = REPACK['unpack'](image)
    require(list(before) == list(after) and len(after) == 4258 and after == update(before, modules, orangefox) and
            (end, platform) == (end2, platform2), 'unexpected OrangeFox or platform changes')
    release = sha(image)
    if release in (TEST19, TEST21):
        expected = relay_table(board_dt.update(base, dt, work), overlay, work)
        if release == TEST21:
            expected = board_dt.interconnect(expected, overlay, work)
        require(orangefox and expected == dt2, 'unexpected display table')
        tree_hash = board_dt.ICC_BASE if release == TEST21 else board_dt.RELAY_BASE
        merged_hash = board_dt.ICC_MERGED if release == TEST21 else board_dt.RELAY_MERGED
    elif orangefox:
        board_dt.validate(base, dt, image, dt2, overlay, work)
        tree_hash, merged_hash = board_dt.BASE, board_dt.MERGED
    else:
        tree = dt[64:REPACK['u'](image, 2100)]
        src, dest = work / 'mtk_leds.dtb', work / 'mtk_leds-merged.dtb'
        src.write_bytes(tree)
        subprocess.run(['fdtoverlay', '-i', src, '-o', dest, overlay], check=True)
        require(dt == dt2 and sha(tree) == AFTER and sha(dest.read_bytes()) == MERGED, 'changed board or merged tree')
        for path in (src, dest):
            check_tree(path, 'mtk_leds')
        tree_hash, merged_hash = AFTER, MERGED
    rec = image[PAGE + len(platform):PAGE + REPACK['u'](image, 24)]
    payload = payload_bytes(base, platform, dt2, table, rec, orangefox)
    require(image.startswith(payload) and REPACK['u'](table2, 108) == len(rec) and
            struct.unpack_from('>4sIIQQQ', image, -64) ==
            (b'AVBf', 1, 0, len(payload), len(payload), 512), 'bad table or AVB layout')
    salt = bytes.fromhex(SALT)
    vbmeta = image[len(payload):len(payload) + 512]
    require(vbmeta.startswith(b'AVB0') and vbmeta[28:32] == bytes(4) and
            b'vendor_boot' + salt + bytes.fromhex(sha(salt + payload)) in vbmeta,
            'wrong AVB algorithm, salt or digest')
    files, platform_hash = recovery_files(image)
    order = files['modules.load'].decode().splitlines()
    require(len(files) == 215 and len(order) == len(set(order)) == 186 and
            order.index(LED) < order.index(DRM) < order.index('leds-mtk-pwm.ko') and
            files['modules.load'] == files['modules.load.recovery'], 'early provider order changed')
    return {'image_sha256': sha(image), 'source': TEST11, 'size': len(image), 'avb': 'NONE',
            'payload': len(payload), 'platform': platform_hash, 'dtb': tree_hash, 'merged': merged_hash,
            'entries': len(after), 'checksums': len(files), 'early': len(order),
            'changed': [key for key in after if after[key] != before[key]],
            'modules': {name: identity(obj) for name, obj in modules.items()}}


def assemble(test11, bundle, drm, leds, overlay, strip, avbtool, output, orangefox=False, relay=False,
             mmqos=False):
    require(not output.exists() and not output.is_symlink(), 'use a fresh output directory')
    require(not relay or orangefox, 'use --orangefox with --relay')
    require(not mmqos or relay, 'use --relay with --mmqos')
    base = test11.read_bytes()
    require(sha(base) == TEST11, 'expected original TEST11')
    with tempfile.TemporaryDirectory(dir=output.parent) as tmp:
        root = Path(tmp) / ('test14' if orangefox else 'test13')
        root.mkdir()
        modules = {DRM: strip_target(bundle, drm, strip, root)}
        led = led_lab.checked(bundle, leds)
        subprocess.run([strip, '--strip-debug', '-o', root / LED, leds / LED], check=True)
        modules[LED] = (root / LED).read_bytes()
        require(led['contract'] == led_lab.verify(bundle, root, 'target') and
                identity(modules[LED])['btf'] == led['split_btf'][LED], 'wrong stripped LED contract')
        records, trailer, platform, dt, table = REPACK['unpack'](base)
        rec = compress(update(records, modules, orangefox), trailer)
        del records
        image = root / 'vendor_boot.img'
        if orangefox:
            dt = board_dt.update(base, dt, Path(tmp))
        if relay:
            dt = relay_table(dt, overlay, Path(tmp))
        if mmqos:
            dt = board_dt.interconnect(dt, overlay, Path(tmp))
        image.write_bytes(payload_bytes(base, platform, dt, table, rec, orangefox))
        subprocess.run([avbtool, 'add_hash_footer', '--image', image, '--partition_name', 'vendor_boot',
                        '--partition_size', str(len(base)), '--hash_algorithm', 'sha256',
                        '--algorithm', 'NONE', '--salt', SALT], check=True)
        subprocess.run([avbtool, 'verify_image', '--image', image], check=True)
        report = validate(base, image.read_bytes(), modules, overlay, Path(tmp), orangefox)
        require(not relay or report['image_sha256'] == (TEST21 if mmqos else TEST19),
                'use the TEST17 modules for the PQ trial')
        (root / 'image.json').write_text(json.dumps(report, indent=2) + '\n')
        root.rename(output)
    print(json.dumps(report, indent=2))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ('test11', 'bundle', 'drm', 'leds', 'overlay', 'strip', 'avbtool', 'output'):
        parser.add_argument(arg, type=Path)
    parser.add_argument('--orangefox', action='store_true', help='include the TEST14 listener, report and board DT')
    parser.add_argument('--relay', action='store_true', help='apply the TEST19 display overlay before the ROM DTBO')
    parser.add_argument('--mmqos', action='store_true', help='apply TEST21 MMQoS cell count on top of TEST19')
    assemble(**vars(parser.parse_args()))
