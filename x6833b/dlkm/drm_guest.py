#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Run real DRM core checks with virtual panels and the X6833B ABI converter."""
import argparse
import json
from pathlib import Path
import re
import tempfile

from elftools.elf.elffile import ELFFile

from drm_lab import DRM, PEER, REPLAY, TEST9, digest, verify_build
import guest
from pair import HERE, IMAGE_SHA, VENDOR_SHA, require
from test9_stage import ANDROID, REPORT, norm
from vcu_guest import clients


def validate(text, btf):
    expected = [f'DRM_PASS:bits={bits} {case}' for bits, ls, ps in ((32, 136, 20), (64, 168, 32))
                for case in ('permissions', f'layers={ls}', 'boot-frame', f'panels={ps}', 'prefix-and-dispatch')]
    require([line for line in text.splitlines() if line.startswith('DRM_PASS:')] == expected,
            'incomplete or reordered display cases')
    require(not re.search(r'DRM_FAIL|X6833B-LAB-FAIL|Unknown symbol|disagrees about version|'
                          r'module verification failed|invalid module format', text, re.I),
            'display runtime error')
    require(btf + '  /sys/kernel/btf/x6833b_drm_test' in text and 'DRM_UNLOADED' in text,
            'unconfirmed virtual module identity or cleanup')


def validate_replay(text, btf):
    pairs = re.findall(r'^HRT_PAIR:bits=(\d+) case=(\d+) layers=(\d+) indices=(\d+),(\d+) '
                       r'weights=(\d+),(\d+)$', text, re.M)
    expected = [(bits, case, 3 if case == 4 else 1) for bits in (32, 64) for case in range(5)]
    require(len(pairs) == len(expected), 'missing HRT comparisons')
    for i, row in enumerate(pairs):
        bits, case, n, old, native, weight, ref = map(int, row)
        require((bits, case, n) == expected[i] and old == i * 2 + 1 and native == old + 1 and
                weight == ref == n * 400, 'unexpected HRT results')
    require(re.findall(r'^HRT_MATCH:bits=(\d+)$', text, re.M) == ['32', '64'] and
            text.count('gles invalid, disp:3, head:0, tail:0') == 2 and
            text.count('gles invalid') == 2 and text.count('check_disp_info fail') == 2 and
            re.findall(r'layering_rule_start error:(-?\d+)', text) == ['-14', '-14'] and
            'Inv ovl:' not in text,
            'missing negative controls or unexpected layering failure')
    require(btf + '  /sys/kernel/btf/x6833b_hrt_test' in text and
            re.findall(r'HRT_BLOBS:frames=(\d+) verified=(\d+)', text) == [('20', '1')] and
            text.count('HRT_UNLOADED') == 1 and
            not re.search('DRM_FAIL|Unknown symbol|X6833B-LAB-FAIL|invalid module format|'
                          'module verification failed|disagrees about version', text, re.I),
            'invalid HRT replay identity, blob accounting or cleanup')


def code(path):
    """Compare instructions before linking; module-name strings change relocation offsets."""
    with path.open('rb') as stream:
        text = ELFFile(stream).get_section_by_name('.text')
        require(text and text.data_size, 'missing code: ' + str(path))
        return text.data()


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
    files = {'lib/modules/' + n: mods[norm(n)].path for n in manifest['vendor_boot']
             if norm(n) in closure[:-1]}
    files['lib/modules/' + REPLAY] = peer / REPLAY
    return files


def execute(pair, bundle, target, peer, fixture, llvm, busybox, log, replay=None):
    board, virtual = (json.loads((root / 'build.json').read_text()) for root in (target, peer))
    test, variant = (REPLAY, 'replay') if replay else (PEER, 'guest')
    require(board.get('drm') == 'target' and virtual.get('drm') == variant and
            board['image'] == virtual['image'] == IMAGE_SHA == digest(pair / 'Image') and
            board['contract'] == verify_build(bundle, target, 'target') and
            board['modules'] == {DRM: digest(target / DRM)} and
            virtual['modules'] == {test: digest(peer / test)}, 'wrong display builds')
    for name in board['sources'] if replay else ('x6833b_drm.h', 'x6833b_drm.c', 'Kbuild'):
        require(board['sources'][name] == virtual['sources'][name] == digest(target / name) ==
                digest(peer / name), 'board/guest source mismatch: ' + name)
    objects = ['x6833b_drm.o']
    if replay:
        objects += ['mtk_layering_rule.o', 'mtk_layering_rule_base.o', 'platform/mtk_drm_6789.o']
    for name in objects:
        require(code(target / name) == code(peer / name), 'board/guest code mismatch: ' + name)
    if replay:
        files = replay_files(replay, peer)
        script = 'set -eu\n' + ''.join('insmod /' + path + '\n' for path in files) + '''
sha256sum /sys/kernel/btf/x6833b_hrt_test
pair=$(cat /sys/class/drm/card0/dev)
mknod -m 600 /dev/card0 c ${pair%:*} ${pair#*:}
for bits in 32 64; do
    timeout 30 /client$bits replay
done
rmmod x6833b_hrt_test
test ! -e /sys/module/x6833b_hrt_test
test ! -e /sys/class/drm/card0
echo HRT_UNLOADED
'''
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
    timeout 25 /client$bits
done
rmmod x6833b_drm_test
test ! -e /sys/module/x6833b_drm_test
test ! -e /sys/class/drm/card0
test ! -e /sys/class/drm/renderD128
echo DRM_UNLOADED
'''
    with tempfile.TemporaryDirectory(dir=log.parent) as tmp:
        files.update({p.name: p for p in clients(llvm, Path(tmp).resolve(), HERE / 'drm/client.c')})
        text = guest.run(pair / 'Image', fixture / 'lab.dtb', busybox, script, files, log,
                         registers=fixture / 'sram.bin', firmware=pair / 'tfa.bin')
    if replay:
        validate_replay(text, virtual['split_btf'][REPLAY])
        print('HRT: two BSP negative controls, 10 matched pairs, 20 frames, software CRTC only')
    else:
        validate(text, virtual['split_btf'][PEER])
        print('DRM: 10/10 ARM32 and ARM64 cases passed; virtual panels, no physical display')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('pair', 'bundle', 'target', 'peer', 'fixture', 'llvm', 'busybox', 'log'):
        parser.add_argument(name, type=Path)
    parser.add_argument('--replay', type=Path, metavar='STAGE', help='use the HRT fixture with TEST9 providers')
    execute(**vars(parser.parse_args()))
