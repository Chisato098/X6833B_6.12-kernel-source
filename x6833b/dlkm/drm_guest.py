#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Run real DRM core checks with virtual panels and the X6833B ABI converter."""
import argparse
import json
from pathlib import Path
import re
import shutil
import struct
import subprocess
import tempfile

from elftools.elf.elffile import ELFFile

from backlight_guest import check_pulses
from drm_lab import DRM, PEER, REPLAY, TEST9, digest, verify_build
import guest
from pair import HERE, IMAGE_SHA, VENDOR_SHA, require
from test9_stage import ANDROID, REPORT, norm
from vcu_guest import clients


# nolibc printf writes individual fields. Print the records after the last
# ioctl, so printk diagnostics from the next test cannot split a UART line.
CLIENT = '''
run_client() {
    timeout "$@" >>/tmp/clients || { cat /tmp/clients; exit 1; }
}
'''


def validate(text, btf):
    expected = [f'DRM_PASS:bits={bits} {case}' for bits, ls, ps in ((32, 136, 20), (64, 168, 32))
                for case in ('permissions', f'layers={ls}', 'boot-frame', f'panels={ps}', 'prefix-and-dispatch', 'pq=21')]
    require([line for line in text.splitlines() if line.startswith('DRM_PASS:')] == expected,
            'incomplete or reordered display cases')
    require(not re.search(r'DRM_FAIL|X6833B-LAB-FAIL|Unknown symbol|disagrees about version|'
                          r'module verification failed|invalid module format', text, re.I),
            'display runtime error')
    require(btf + '  /sys/kernel/btf/x6833b_drm_test' in text and 'DRM_UNLOADED' in text,
            'unconfirmed virtual module identity or cleanup')


def validate_replay(text, btf):
    modes = {120: 54, 90: 899, 60: 2588}
    decisions = re.findall(r'DSI_MODES:(\d+)->(\d+) flags=(\d+) vfp=(\d+)', text)
    require([tuple(map(int, row)) for row in decisions] ==
            [(src, dst, int(src != dst), modes[dst]) for src in modes for dst in modes],
            'missing or unexpected NT36672E mode decision')
    pairs = re.findall(r'^HRT_PAIR:bits=(\d+) case=(\d+) layers=(\d+) mode=(\d+) indices=(\d+),(\d+) '
                       r'weights=(\d+),(\d+)$', text, re.M)
    # (inputs, mode index, overlap units). The software bound is six full layers;
    # the pre-composited 20-layer GLES range counts as one.
    frames = [(1, 0, 1)] * 4 + [(3, 0, 3), (4, 2, 4), (5, 1, 3), (8, 0, 6),
                               (12, 2, 3), (20, 2, 1), (3, 1, 3), (2, 0, 2)]
    expected = [(bits, case, n, mode, units * 400) for bits in (32, 64)
                for case, (n, mode, units) in enumerate(frames)]
    require(len(pairs) == len(expected), 'missing HRT comparisons')
    for i, row in enumerate(pairs):
        bits, case, n, mode, old, native, weight, ref = map(int, row)
        require((bits, case, n, mode, weight) == expected[i] and old == i * 2 + 1 and
                native == old + 1 and weight == ref, 'unexpected HRT results')
    require(re.findall(r'^HRT_MATCH:bits=(\d+)$', text, re.M) == ['32', '64'] and
            text.count('gles invalid, disp:3, head:0, tail:0') == 2 and
            text.count('gles invalid') == 2 and text.count('check_disp_info fail') == 2 and
            re.findall(r'layering_rule_start error:(-?\d+)', text) == ['-14', '-14'] and
            'Inv ovl:' not in text,
            'missing negative controls or unexpected layering failure')
    require(btf + '  /sys/kernel/btf/x6833b_hrt_test' in text and
            re.findall(r'HRT_BLOBS:frames=(\d+) verified=(\d+)', text) == [('48', '1')] and
            text.count('HRT_UNLOADED') == 1 and
            not re.search('DRM_FAIL|Unknown symbol|X6833B-LAB-FAIL|invalid module format|'
                          'module verification failed|disagrees about version', text, re.I),
            'invalid HRT replay identity, blob accounting or cleanup')


def validate_picture(text, btf, led_btf=None, relay=False):
    values = [2559, 0, 4095, 4095, 1400, 1329, 1400, 1723, 1100, 1723, 0, 0, 0, 1638]
    sequence = {32: [1638, 1638, 1, 0, 0, 1228, 1274], 64: [1228]}
    if led_btf:
        check_pulses(text)
        require(led_btf + '  /sys/kernel/btf/leds_mtk' in text and text.count('LED_REBOUND') == 1,
                'wrong LED core or missing PWM rebind')
        sequence[32][2] = 2
        sequence[32][:0] = [1638, 1638, 1638, 0, 0, 1638]
        values += [0, 0, 1638, 2123, 1638, 2123, 0, 0, 2, 0, 1638]
        if relay:
            values += [824, 3188, 1638, 3188, 0, 1638]
    expected = [(bits, level, level * 39385 // 4095) for bits in (32, 64)
                for level in sequence[bits] + values]
    observed = re.findall(r'^PQ_PWM:bits=(\d+) level=(\d+) ns=(\d+)$', text, re.M)
    require([tuple(map(int, row)) for row in observed] == expected,
            'unexpected AAL or CCORR duty cycle')
    hist = '6' if led_btf else '5'
    require(re.findall(r'^PQ_PATH:bits=(\d+) routes=21 hist=(\d+)$', text, re.M) == [('32', hist), ('64', hist)] and
            btf + '  /sys/kernel/btf/x6833b_hrt_test' in text and text.count('PQ_UNLOADED') == 1 and
            not re.search('DRM_FAIL|Unknown symbol|X6833B-LAB-FAIL|invalid module format|'
                          'module verification failed|disagrees about version|can not find leds by', text, re.I),
            'PQ callback, module or removal error')
    stop = re.findall(r'PQ_STOP:packets=0 completions=(\d+) waits=(\d+) lut=20 reused=45188 flips=18 error=0', text)
    require(re.findall(r'^PQ_RECOVERED:bits=(\d+) timeout=1 alloc=2 relay=3$', text, re.M) == ['32', '64'] and
            re.findall(r'^PQ_CCORR:bits=(\d+) resume=2 linear_preserved=1$', text, re.M) == ['32', '64'] and
            re.findall(r'^PQ_GAMMA:bits=(\d+) rgb=1024 bypass=1 resume=2$', text, re.M) == ['32', '64'] and
            len(stop) == 1 and int(stop[0][0]) >= 80 and int(stop[0][1]) == int(stop[0][0]) + 15,
            'missing gamma bank flips, completion, failure recovery or packet cleanup')
    return len(expected)


def validate_kms(text, btf, baseline=False):
    cases = [('BASELINE', 'linear=ok legacy_alpha=missing premult=EINVAL')] if baseline else [
        ('PANEL', 'modes=3 planes=15 caps=0x9047'),
        ('REJECT', 'ranges=2 modifiers=5 protected=2'),
        ('MATRIX', 'invalid=4 rollback=4'),
        ('FADE', 'levels=256 readbacks=16 layers=2 retained=1'),
        ('REPEAT', 'range=32 test_only=1 fence=1 rollback=5 restored=1'),
        ('COLORS', 'formats=9 dim=1 native=1'),
        ('ROUTE', 'frames=8 afbc=4 ext=2 fences=24 modes=3')]
    if not baseline:
        require(re.findall(r'KMS_HRT:applied=(\d+) released=(\d+) errors=(\d+)', text) == [('24', '24', '0')] and
                not re.search('gles invalid|layering_rule_start error|check_disp_info fail|Inv ovl:|NULL comp error|'
                              'lyeblob lost ID|wrong fbdc input|abnormal scn|empty crtc state', text),
                'KMS layering, dispatch or cleanup failure')
    expected = [f'KMS_{case}:bits={bits} {detail}' for bits in (32, 64) for case, detail in cases]
    if not baseline:
        sync = [f'KMS_{case}:bits={bits} {detail}' for bits in (32, 64) for case, detail in (
            cases[0], ('TIMELINE', 'inputs=8 presents=4 queued=1 sf=0 matrices=4 cycle=1'))]
        expected = sync + expected
        require(re.findall(r'KMS_SYNC:.*', text) == ['KMS_SYNC:presented=8 matrices=8 blanks=2 resumes=2'] and
                re.findall(r'KMS_SYNC_STOP:.*', text) == ['KMS_SYNC_STOP:sessions=1 timelines=34 pending=0 freed=4']
                and not re.search('import buf handle fail|Cannot get color matrix blob|create Fence Object failed', text),
                'KMS timeline or color matrix mismatch')
    require(re.findall(r'^KMS_\w+:bits=.*$', text, re.M) == expected and
            re.findall(r'KMS_STOP:buffers=(\d+)', text) == ['0'] and
            text.count('KMS_UNLOADED') == 1 and btf + '  /sys/kernel/btf/x6833b_hrt_test\n' in text and
            not re.search('DRM_FAIL|X6833B-LAB-FAIL|Unknown symbol|disagrees about version|invalid module format|'
                          'module verification failed', text, re.I), 'KMS replay mismatch')


def code(path):
    """Compare instructions before linking; module-name strings change relocation offsets."""
    with path.open('rb') as stream:
        text = ELFFile(stream).get_section_by_name('.text')
        require(text and text.data_size, 'missing code: ' + str(path))
        return text.data()


def callback(path, name):
    """Compare code even when the lab bindings move local BL targets within .text."""
    with path.open('rb') as stream:
        elf = ELFFile(stream)
        table = elf.get_section_by_name('.symtab')
        fn, = table.get_symbol_by_name(name) or []
        index, start, size = (fn[k] for k in ('st_shndx', 'st_value', 'st_size'))
        text = elf.get_section(index)
        require(text.name == '.text' and 0 < size <= text.data_size - start and
                size % 4 == 0 and elf['e_machine'] == 'EM_AARCH64', 'bad function ' + name)
        targets = {s['st_value']: s.name for s in table.iter_symbols()
                   if s['st_shndx'] == index and s['st_info']['type'] == 'STT_FUNC' and s['st_size']}
        result = []
        for off, (word,) in enumerate(struct.iter_unpack('<I', text.data()[start:start + size])):
            if word >> 26 == 0x25 and word != 0x94000000:  # BL with a resolved imm26
                delta = (word & 0x1ffffff) - (word & 0x2000000)
                result.append(targets[start + 4 * (off + delta)])
            else:
                result.append(word)
        return result


def mode_bytes(path, name):
    with path.open('rb') as stream:
        elf = ELFFile(stream)
        symbol, = elf.get_section_by_name('.symtab').get_symbol_by_name(name) or []
        start = symbol['st_value']
        require(symbol['st_size'] == 360, 'expected three V908 display modes')
        data = elf.get_section(symbol['st_shndx']).data()[start:start + 360]
        require(len(data) == 360, 'short mode list')
        return data


def replay_files(stage, peer):
    manifest = json.loads((stage / 'stages.json').read_text())
    require(manifest['vendor_boot_sha256'] == VENDOR_SHA and
            manifest['sha256']['vendor_boot/lib/modules/' + DRM] == TEST9, 'use the original TEST9 stage')
    mods = {}
    for name in manifest['vendor_boot']:
        path = 'vendor_boot/lib/modules/' + name
        require(digest(stage / path) == manifest['sha256'][path], 'changed provider ' + name)
        mods[norm(name)] = REPORT['read_module'](stage / path)
    closure = ANDROID['ordered'](mods, ['mediatek_drm'])
    require(len(closure) == 33 and closure[-1] == 'mediatek_drm', 'review DRM dependency closure')
    require(mode_bytes(mods['panel_x6833b'].path, 'nt36672e_modes') == mode_bytes(peer / REPLAY, 'hx_modes'),
            'replay timings do not match the actual panel module')
    files = {'lib/modules/' + n: mods[norm(n)].path for n in manifest['vendor_boot']
             if norm(n) in closure[:-1]}
    files['lib/modules/' + REPLAY] = peer / REPLAY
    return files


def kms_tree(virt, merged, dest):
    """Copy the two option arrays from the merged phone tree, without any real MMIO nodes."""
    import board_dt
    from display_image import MERGED
    require(merged and digest(merged) in (MERGED, board_dt.MERGED, *board_dt.RELAY_TREES),
            'use the X6833B merged display tree')
    original, guest_node = '/soc/dispsys_config@14000000', '/x6833b-kms'
    shutil.copyfile(virt, dest)
    subprocess.run(['fdtput', '-c', dest, guest_node], check=True)
    for key, kind in (('helper-name', 's'), ('helper-value', 'u')):
        cmd = ['fdtget', '-t', kind]
        raw = subprocess.check_output([*cmd, merged, original, key])
        props = raw.decode('ascii').split()
        require(len(props) == 50, 'unexpected display helper count')
        subprocess.run(['fdtput', '-t', kind, dest, guest_node, key, *props], check=True)
        require(subprocess.check_output([*cmd, dest, guest_node, key]) == raw, 'helper mismatch: ' + key)


def check_builds(pair, bundle, target, peer, replay, modeset, baseline=False):
    board, virtual = (json.loads((root / 'build.json').read_text()) for root in (target, peer))
    test, variant = (REPLAY, 'replay') if replay else (PEER, 'guest')
    require(board.get('drm') == 'target' and virtual.get('drm') == variant and
            board['image'] == virtual['image'] == IMAGE_SHA == digest(pair / 'Image') and
            board['contract'] == verify_build(bundle, target, 'target') and
            board['modules'] == {DRM: digest(target / DRM)} and
            virtual['modules'] == {test: digest(peer / test)}, 'wrong display builds')
    for name in board['sources'] if replay else ('x6833b_drm.h', 'x6833b_drm.c', 'x6833b_pq.c', 'Kbuild'):
        require(board['sources'][name] == virtual['sources'][name] == digest(target / name) ==
                digest(peer / name), 'board/guest source mismatch: ' + name)
    objects = ['x6833b_drm.o', 'x6833b_pq.o']
    if replay:
        objects += ['mtk_layering_rule.o', 'mtk_layering_rule_base.o', 'platform/mtk_drm_6789.o',
                    'mtk_dsi.o', 'mtk_disp_pq_helper.o', 'mtk_drm_plane.o', 'mtk_drm_fb.o']
    if modeset:
        checks = {('mtk_disp_ovl.o', 'replay_ovl.o'): ['mtk_ovl_layer_config'],
                  ('mtk_drm_crtc.o', 'replay_crtc.o'): ['mtk_drm_crtc_set_property', 'mtk_drm_crtc_get_property',
                                                        'mtk_drm_crtc_duplicate_state']}
        if not baseline:
            checks['mtk_disp_ovl.o', 'replay_ovl.o'] += ['compr_l_config_AFBC_V1_2', 'mtk_ovl_connect',
                                                         'mtk_ovl_config', 'mtk_ovl_start']
            checks['mtk_drm_crtc.o', 'replay_crtc.o'] += ['mtk_drm_crtc_plane_update', 'mtk_drm_crtc_plane_disable',
                                                          'mtk_drm_crtc_mode_check', 'mtk_drm_crtc_getfence_ioctl',
                                                          'mtk_drm_crtc_get_sf_fence_ioctl', 'mtk_drm_crtc_release_fence']
            checks['mtk_drm_drv.o', 'replay_drv.o'] = ['mtk_atomic_check', 'mtk_atomic_commit', 'mtk_atomic_complete',
                                                        'mtk_drm_get_display_caps_ioctl',
                                                        'mtk_drm_get_master_info_ioctl', 'mtk_drm_get_info_ioctl',
                                                        'mtk_drm_get_panel_info',
                                                        'mtk_drm_suspend_release_present_fence']
            checks['mtk_fence.o', 'replay_fence.o'] = ['mtk_fence_init', 'mtk_fence_prepare_buf', 'mtk_release_fence',
                                                        'mtk_release_layer_fence', 'mtk_release_present_fence']
            objects += ['mtk_drm_helper.o', 'mtk_drm_gem.o', 'mtk_drm_session.o']
        for (src, test_obj), names in checks.items():
            for name in names:
                require(callback(target / src, name) == callback(peer / test_obj, name),
                        'board/guest KMS callback mismatch: ' + name)
    for name in objects:
        require(code(target / name) == code(peer / name), 'board/guest code mismatch: ' + name)
    return virtual


def execute(pair, bundle, target, peer, fixture, llvm, busybox, log, replay=None, picture=None, leds=None,
            modeset=False, baseline=False, display_options=None):
    require(not picture or replay, 'the picture test needs the MT6789 replay and its providers')
    require(not modeset or (replay and not picture), 'the KMS replay needs its own virtual display')
    require(not baseline or modeset, 'the pre-fix control needs the KMS replay')
    require(bool(display_options) == (modeset and not baseline), 'supply --display-options for current KMS')
    require(not leds or picture, 'the LED test requires a picture replay')
    led_btf = None
    virtual = check_builds(pair, bundle, target, peer, replay, modeset, baseline)
    if replay:
        files = replay_files(replay, peer)
        script = 'set -eu\n' + ''.join('insmod /' + path + '\n' for path in files) + '''
sha256sum /sys/kernel/btf/x6833b_hrt_test
pair=$(cat /sys/class/drm/card0/dev)
mknod -m 600 /dev/card0 c ${pair%:*} ${pair#*:}
for bits in 32 64; do
    run_client 30 /client$bits replay
done
rmmod x6833b_hrt_test
test ! -e /sys/module/x6833b_hrt_test
test ! -e /sys/class/drm/card0
echo HRT_UNLOADED
'''
        if modeset:
            args = '/client$bits baseline' if baseline else '/client$bits'
            script = script.replace(REPLAY + '\n', REPLAY + ' modeset=1\n').replace(
                '/client$bits replay', args).replace('HRT_UNLOADED', 'KMS_UNLOADED')
            if not baseline:
                # Use the fresh GCE slots before the routing test writes
                # intentionally stale/sentinel fence indices into them.
                script = script.replace('for bits in', '''for bits in 32 64; do
    run_client 30 /client$bits timeline
done
for bits in''')
        if picture:
            import board_dt
            enabled = int(digest(picture) not in board_dt.RELAY_TREES)
            script = script.replace(REPLAY + '\n', REPLAY + ' picture=1\n').replace(
                'for bits in', '''insmod /lib/modules/pwm-mtk-disp.ko
insmod /lib/modules/leds-mtk-pwm.ko
mount -t debugfs none /sys/kernel/debug
test "$(cat /sys/class/leds/lcd-backlight/connector_id)" = 47
for bits in''').replace('/client$bits replay', '/client$bits picture').replace(
                'rmmod x6833b_hrt_test', '''rmmod leds_mtk_pwm
test ! -e /sys/class/leds/lcd-backlight
rmmod x6833b_hrt_test''').replace('HRT_UNLOADED', 'PQ_UNLOADED')
            for name in ('pwm-mtk-disp.ko', 'leds-mtk-pwm.ko'):
                files['lib/modules/' + name] = replay / 'vendor_boot/lib/modules' / name
            if leds:
                import led_lab
                led_btf = led_lab.checked(bundle, leds)['split_btf'][led_lab.LED]
                files['lib/modules/' + led_lab.LED] = leds / led_lab.LED
                script = script.replace('insmod /lib/modules/pwm-mtk-disp.ko', '''
sha256sum /sys/kernel/btf/leds_mtk
/client32 disconnect
insmod /lib/modules/pwm-mtk-disp.ko''').replace('test "$(cat /sys/class/leds/lcd-backlight/connector_id)" = 47', '''
led=/sys/class/leds/lcd-backlight
test "$(cat "$led/connector_id")" = 0
test "$(cat "$led/mt_brightness_hw_changed")" = 1638
run_client 10 /client32 panel-led
test "$(cat "$led/connector_id")" = 47
rmmod leds_mtk_pwm
test ! -e "$led"
insmod /lib/modules/leds-mtk-pwm.ko
test "$(cat "$led/connector_id")" = 47
test "$(cat "$led/mt_brightness_hw_changed")" = 1638
echo LED_REBOUND''').replace('/client$bits picture', '/client$bits picture-led')
                if not enabled:
                    script = script.replace('picture-led', 'picture-relay')
    else:
        files = {'lib/modules/' + PEER: peer / PEER}
        script = '''set -eu
insmod /lib/modules/x6833b_drm_test.ko
sha256sum /sys/kernel/btf/x6833b_drm_test
for node in card0 renderD128; do
    pair=$(cat /sys/class/drm/$node/dev)
    mknod -m 600 /dev/$node c ${pair%:*} ${pair#*:}
done
chown 1000 /dev/card0
for bits in 32 64; do
    run_client 25 /client$bits
done
rmmod x6833b_drm_test
test ! -e /sys/module/x6833b_drm_test
test ! -e /sys/class/drm/card0
test ! -e /sys/class/drm/renderD128
echo DRM_UNLOADED
'''
    script = CLIENT + script + 'cat /tmp/clients\n'
    with tempfile.TemporaryDirectory(dir=log.parent) as tmp:
        source = HERE / 'drm' / ('kms_client.c' if modeset else 'client.c')
        files.update({p.name: p for p in clients(llvm, Path(tmp).resolve(), source)})
        dtb = fixture / 'lab.dtb'
        if display_options:
            dtb = Path(tmp) / 'kms.dtb'
            kms_tree(fixture / 'lab.dtb', display_options, dtb)
        if picture:
            from backlight_guest import pwm_tree
            pwm = Path(tmp) / 'pwm.dtb'
            pwm_tree(fixture / 'lab.dtb', picture, pwm, 'mtk_leds')
            dtb = Path(tmp) / 'picture.dtb'
            kms_tree(pwm, picture, dtb)
        text = guest.run(pair / 'Image', dtb, busybox, script, files, log,
                         registers=fixture / 'sram.bin', firmware=pair / 'tfa.bin')
    if modeset:
        validate_kms(text, virtual['split_btf'][REPLAY], baseline)
        if baseline:
            print('KMS baseline: both ABIs accept linear and reject the V898 modifier')
        else:
            print('KMS: ARM32/64, 256 levels, SKIP_CONFIG, nine formats, 24 HRT commits, both OVLs, AFBC, '
                  '16 input and 10 present fences, eight color blobs, two off/on cycles')
    elif picture:
        require(re.findall(r'PQ_OPTION:use_pq=(\d) engines=5 restored=1', text) == [str(enabled)] * 2,
                'wrong merged display policy or relay ownership')
        count = validate_picture(text, virtual['split_btf'][REPLAY], led_btf, not enabled)
        print(f'PQ: use_pq={enabled}, five engines, 21 ARM32/64 commands, synthetic EOF/SOF, '
              f'gamma SRAM, {count} measured virtual PWM states')
    elif replay:
        validate_replay(text, virtual['split_btf'][REPLAY])
        print('DSI: nine mode decisions; HRT: two BSP negative controls, 24 matched pairs, 48 frames, software CRTC')
    else:
        validate(text, virtual['split_btf'][PEER])
        print('DRM: 12/12 ARM32 and ARM64 groups passed, including 21 PQ commands; virtual panels')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('pair', 'bundle', 'target', 'peer', 'fixture', 'llvm', 'busybox', 'log'):
        parser.add_argument(name, type=Path)
    parser.add_argument('--replay', type=Path, metavar='STAGE', help='use the HRT fixture with TEST9 providers')
    parser.add_argument('--picture', type=Path, metavar='DTB', help='replay MT6789 PQ with the merged LED node')
    parser.add_argument('--modeset', action='store_true', help='run real DRM atomic operations against a RAM OVL')
    parser.add_argument('--display-options', type=Path, metavar='DTB', help='merged X6833B tree for KMS')
    parser.add_argument('--baseline', action='store_true', help='expect a TEST12 KMS build and rejected HWC frames')
    parser.add_argument('--leds', type=Path, help='exercise the X6833B LED provider, suspend and rebind')
    execute(**vars(parser.parse_args()))
