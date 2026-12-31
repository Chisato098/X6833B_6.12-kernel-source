# SPDX-License-Identifier: GPL-2.0-only
"""Bounded changes to the single X6833B vendor_boot DT table, before the ROM overlay."""
import struct
import subprocess

from backlight import AFTER, OVERLAY, check_tree
from drm_image import PAGE
from pair import REPACK, require, sha

BASE = '4d1bb485c0d60a7f294d713c5426852e1ff30370a2fe18d997684d20240f1611'
MERGED = '69c95f9143ee4b4b293e05042c79e6c6edba44c454bdb921887909a3de002f3e'
SSPM = '/sspm@10400000'
CORE = '/flashlight_core'
DUP = '/soc/odm/flashlight'


def decode(path):
    return subprocess.check_output(['dtc', '-q', '-Idtb', '-Odts', path], text=True)


def check_delta(before, after):
    """Compare the entire decoded tree, including symbols and every phandle."""
    expected = decode(before)
    for node, props in [('\tsspm@10400000', '\t\tsspm_res_ram_start = <0x00>;\n\t\tsspm_res_ram_size = <0x110000>;'),
                        ('\t\t\tflashlight', '\t\t\t\tstatus = "disabled";')]:
        start = '\n' + node + ' {\n'
        require(expected.count(start) == 1, 'unexpected node: ' + node.strip())
        expected = expected.replace(start, start + props + '\n')
    require(decode(after) == expected, 'unexpected change outside SSPM/duplicate flashlight')


def check_bindings(path):
    def prop(node, key, kind='s'):
        return subprocess.check_output(['fdtget', '-t', kind, path, node, key], text=True).strip()

    check_tree(path, 'mtk_leds')
    require(prop('/', 'compatible') == 'mediatek,MT6789' and
            prop('/', 'model-external-name') == 'Infinix X6833B' and
            prop('/__symbols__', 'sspm') == SSPM and prop(SSPM, 'compatible') == 'mediatek,sspm' and
            prop(SSPM, 'sspm-res-ram-start', 'x') == prop(SSPM, 'sspm_res_ram_start', 'x') == '0' and
            prop(SSPM, 'sspm-res-ram-size', 'x') == prop(SSPM, 'sspm_res_ram_size', 'x') == '110000',
            'expected the two empty LK address cells and stock length')
    require(prop(CORE, 'compatible') == prop(DUP, 'compatible') == 'mediatek,flashlight_core' and
            [prop(CORE, k + '-level', 'u') for k in ('low-battery', 'battery-percent', 'battery-oc')]
            == ['2', '1', '2'] and prop(DUP, 'status') == 'disabled' and
            prop('/soc/odm/flashlights_aw36515', 'status') == 'okay', 'wrong flashlight binding')


def update(base, table, work):
    """Reuse the original table padding. No firmware or physical address is embedded."""
    size = REPACK['u'](base, 2100)
    hdr = struct.unpack_from('>16I', table)
    require(hdr == (0xd7b7ab1e, size, 32, 32, 1, 32, 2048, 0, size - 64, 64, 0, 0, 0, 0, 0, 0) and
            sha(table[64:size]) == AFTER and table[size:] == bytes(-size % PAGE), 'unexpected TEST11 DT table')
    old = work / 'original.dtb'
    new = work / 'mtk_leds.dtb'
    old.write_bytes(table[64:size])
    new.write_bytes(old.read_bytes())
    for kind, node, name, value in [('x', SSPM, 'sspm_res_ram_size', '110000'),
                                    ('x', SSPM, 'sspm_res_ram_start', '0'), ('s', DUP, 'status', 'disabled')]:
        subprocess.run(['fdtput', '-t', kind, new, node, name, value], check=True)
    check_delta(old, new)
    check_bindings(new)
    payload = new.read_bytes()
    total = len(payload) + 64
    require(sha(payload) == BASE and total + (-total % PAGE) == len(table), 'unexpected TEST14 DTB')
    header = bytearray(table[:64])
    struct.pack_into('>I', header, 4, total)
    struct.pack_into('>I', header, 32, len(payload))
    return bytes(header) + payload + bytes(-total % PAGE)


def validate(base, table, image, emitted, overlay, work):
    require(sha(overlay.read_bytes()) == OVERLAY and update(base, table, work) == emitted and
            REPACK['u'](image, 2100) == struct.unpack_from('>I', emitted, 4)[0], 'unexpected DT table or header')
    for stem in ('original', 'mtk_leds'):
        subprocess.run(['fdtoverlay', '-i', work / (stem + '.dtb'), '-o', work / (stem + '-merged.dtb'), overlay],
                       check=True)
    merged = work / 'mtk_leds-merged.dtb'
    check_delta(work / 'original-merged.dtb', merged)
    check_bindings(merged)
    require(sha(merged.read_bytes()) == MERGED, 'unexpected TEST14 overlay result')
