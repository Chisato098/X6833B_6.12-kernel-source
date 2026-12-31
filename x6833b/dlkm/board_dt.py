# SPDX-License-Identifier: GPL-2.0-only
"""Bounded changes to the single X6833B vendor_boot DT table, before the ROM overlay."""
import struct
import subprocess

from backlight import AFTER, OVERLAY, check_tree
from drm_image import PAGE
from pair import REPACK, require, sha

BASE = '4d1bb485c0d60a7f294d713c5426852e1ff30370a2fe18d997684d20240f1611'
MERGED = '69c95f9143ee4b4b293e05042c79e6c6edba44c454bdb921887909a3de002f3e'
RELAY_BASE = '804c280a30ed5ee7d3030e5f613ec796a0e7e6f3f03e1446797e25f98046f2ab'
RELAY_MERGED = '44837c5e8bc9fc757db9eeae36f36187b8a2fcdb8b92dbedf4a3b6da7f9ef3dd'
ICC_BASE = 'eb0757728aba713fd8051262e961720f0984dd6a03e89f2e91a710c9d77220f2'
ICC_MERGED = 'd5c5a62f5dfde10d9c62fe8c8268333b830ec790f8958a06d4a112adf45ba750'
IO_MERGED = '176360ac6aeb229f2d1cd493b5a62bc2cf990a473d4bc279d2269b2d4e1362a1'
RELAY_TREES = (RELAY_MERGED, ICC_MERGED, IO_MERGED)
DISPLAY = '/soc/dispsys_config@14000000'
USE_PQ = 'MTK_DRM_OPT_USE_PQ'
SSPM = '/sspm@10400000'
CORE = '/flashlight_core'
DUP = '/soc/odm/flashlight'


def decode(path):
    return subprocess.check_output(['dtc', '-q', '-Idtb', '-Odts', path], text=True)


def display_values(tree, enabled):
    def get(key, kind='s', node=DISPLAY):
        return subprocess.check_output(['fdtget', '-t', kind, tree, node, key], text=True).strip()

    names = get('helper-name').split()
    values = get('helper-value', 'u').split()
    status = subprocess.check_output(['fdtget', '-t', 's', '-d', 'okay', tree, DISPLAY, 'status'], text=True)
    require(status.strip() == 'okay' and get('compatible') == 'mediatek,mt6789-disp' and
            get('status', node='/v908-legacy') == 'disabled' and
            get('dispsys_config', node='/__symbols__') == '/v908-legacy/legacy-dispsys_config' and
            len(set(names)) == len(names) == len(values) == 50 and names[14] == USE_PQ and
            values[14] == str(int(enabled)), 'unexpected display path or option table')
    return values


def relay(tree, stock, work):
    """Apply a path overlay before LK loads the unmodified stock DTBO."""
    require(sha(tree.read_bytes()) == BASE and sha(stock.read_bytes()) == OVERLAY, 'wrong display inputs')
    values = display_values(tree, True)
    values[14] = '0'
    # A fragment referencing &dispsys_config would modify only the disabled
    # compatibility node. The active 6.12 array has three extra options.
    source = '/dts-v1/; /plugin/; &{' + DISPLAY + '} { helper-value = <' + ' '.join(values) + '>; };'
    overlay, target = work / 'relay.dtbo', work / 'relay.dtb'
    subprocess.run(['dtc', '-@', '-O', 'dtb', '-o', overlay], input=source, text=True, check=True)
    subprocess.run(['fdtoverlay', '-i', tree, '-o', target, overlay], check=True)
    for original, changed, old_hash, new_hash in (
            (tree, target, BASE, RELAY_BASE),
            (work / 'control-merged.dtb', work / 'mtk_leds-merged.dtb', MERGED, RELAY_MERGED)):
        if original != tree:
            for src, dest in ((tree, original), (target, changed)):
                subprocess.run(['fdtoverlay', '-i', src, '-o', dest, stock], check=True)
        before, after = original.read_bytes(), changed.read_bytes()
        require(sha(before) == old_hash and sha(after) == new_hash and len(before) == len(after) and
                [(x, y) for x, y in zip(before, after) if x != y] == [(1, 0)] and
                display_values(changed, False) == values, 'unexpected PQ overlay delta')
        check_bindings(changed)
    return target.read_bytes()


def interconnect(table, stock, work):
    """Patch only the MMQoS supplier on top of the verified TEST19 DT table."""
    from mmqos_guest import PROVIDER, paths

    size = struct.unpack_from('>I', table, 4)[0]
    require(sha(table[64:size]) == RELAY_BASE and sha(stock.read_bytes()) == OVERLAY and
            table[size:] == bytes(-size % PAGE), 'wrong MMQoS overlay inputs')
    old, new = work / 'relay.dtb', work / 'mmqos.dtb'
    old.write_bytes(table[64:size])
    overlay, merged = work / 'mmqos.dtbo', work / 'mtk_leds-merged.dtb'
    source = '/dts-v1/; /plugin/; &{' + PROVIDER + '} { #interconnect-cells = <1>; };'
    subprocess.run(['dtc', '-@', '-O', 'dtb', '-o', overlay], input=source, text=True, check=True)
    subprocess.run(['fdtoverlay', '-i', old, '-o', new, overlay], check=True)
    for src, dest in ((old, work / 'relay-merged.dtb'), (new, merged)):
        subprocess.run(['fdtoverlay', '-i', src, '-o', dest, stock], check=True)
    for before, after, digest in ((old, new, ICC_BASE), (work / 'relay-merged.dtb', merged, ICC_MERGED)):
        expected = decode(before)
        start = '\n\t\tinterconnect {\n'
        require(expected.count(start) == 1 and sha(after.read_bytes()) == digest and
                decode(after) == expected.replace(start, start + '\t\t\t#interconnect-cells = <0x01>;\n') and
                paths(before, True) == paths(after, False), 'unexpected MMQoS overlay change')
        display_values(after, False)
        check_bindings(after)
    data = new.read_bytes()
    total = len(data) + 64
    require(total == size + 16 and total <= len(table), 'MMQoS property exceeds DT table padding')
    header = bytearray(table[:64])
    struct.pack_into('>I', header, 4, total)
    struct.pack_into('>I', header, 32, len(data))
    return bytes(header) + data + bytes(len(table) - total)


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
