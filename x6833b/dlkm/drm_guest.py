#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Run real DRM core checks with virtual panels and the X6833B ABI converter."""
import argparse
import json
from pathlib import Path
import re
import tempfile

from drm_lab import DRM, PEER, digest, verify_build
import guest
from pair import HERE, IMAGE_SHA, require
from vcu_guest import clients


def validate(text, btf):
    expected = [f'DRM_PASS:bits={bits} {case}' for bits, ls, ps in ((32, 136, 20), (64, 168, 32))
                for case in ('permissions', f'layers={ls}', f'panels={ps}', 'prefix-and-dispatch')]
    require([line for line in text.splitlines() if line.startswith('DRM_PASS:')] == expected,
            'incomplete or reordered display cases')
    require(not re.search(r'DRM_FAIL|X6833B-LAB-FAIL|Unknown symbol|disagrees about version|'
                          r'module verification failed|invalid module format', text, re.I),
            'display runtime error')
    require(btf + '  /sys/kernel/btf/x6833b_drm_test' in text and 'DRM_UNLOADED' in text,
            'unconfirmed virtual module identity or cleanup')


def execute(pair, bundle, target, peer, fixture, llvm, busybox, log):
    board, virtual = (json.loads((root / 'build.json').read_text()) for root in (target, peer))
    require(board.get('drm') == 'target' and virtual.get('drm') == 'guest' and
            board['image'] == virtual['image'] == IMAGE_SHA == digest(pair / 'Image') and
            board['contract'] == verify_build(bundle, target, 'target') and
            board['modules'] == {DRM: digest(target / DRM)} and
            virtual['modules'] == {PEER: digest(peer / PEER)}, 'wrong display builds')
    for name in ('x6833b_drm.h', 'x6833b_drm.c', 'Kbuild'):
        require(board['sources'][name] == virtual['sources'][name] == digest(target / name) ==
                digest(peer / name), 'board/guest source mismatch: ' + name)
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
        files = {'lib/modules/' + PEER: peer / PEER}
        files.update({p.name: p for p in clients(llvm, Path(tmp).resolve(), HERE / 'drm/client.c')})
        text = guest.run(pair / 'Image', fixture / 'lab.dtb', busybox, script, files, log,
                         registers=fixture / 'sram.bin', firmware=pair / 'tfa.bin')
    validate(text, virtual['split_btf'][PEER])
    print('DRM: 8/8 ARM32 and ARM64 cases passed; virtual panels, no physical display')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('pair', 'bundle', 'target', 'peer', 'fixture', 'llvm', 'busybox', 'log'):
        parser.add_argument(name, type=Path)
    execute(**vars(parser.parse_args()))
