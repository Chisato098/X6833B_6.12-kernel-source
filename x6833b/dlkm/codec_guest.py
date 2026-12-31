#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the V4L2 device contexts against an independent HiOS VCU peer."""
import argparse
import json
from pathlib import Path
import re
import tempfile

from build import HERE, digest
import codec_lab
import guest
from pair import IMAGE_SHA, require
from ports import functions
from test9_stage import norm
from vcu_guest import clients, dependencies, device_tree


def validate(text, split, baseline):
    expected = []
    for bits in (32, 64):
        if baseline:
            expected.append(f'CODEC_CONTROL:bits={bits} msg=A100 timeout=1 signal=9')
        for legacy in ((0,) if baseline else (1, 0)):
            for enc, n in enumerate((128, 64)):
                if legacy:
                    expected.append(f'CODEC_RECOVERY:bits={bits} enc={enc} malformed=9 contexts={4-2*enc} extra=1')
                expected.append(f'CODEC_PASS:bits={bits} legacy={legacy} enc={enc} formats={n} sizes={n}')
    require([row for row in text.splitlines() if row.startswith('CODEC_')] == expected,
            'missing, reordered or unexpected codec results')
    count = 2 if baseline else 0
    require(text.count('ack time out') == text.count('vcu ipi 1 ack time out !0') == count and
            text.count('vpud killed IPI fail') == text.count('msg_id=A100 status=-5') == count and
            not re.search(r'Invalid cmd_number|Unknown cmd|Unknown symbol|disagrees about version|'
                          'invalid module format|Call trace:|module verification failed|X6833B-LAB-FAIL', text),
            'unexpected IPI or module failure')
    for name, btf in split.items():
        require(text.count(btf + '  /sys/kernel/btf/' + norm(name) + '\n') == 1, 'wrong live BTF: ' + name)


def execute(pair, stage, bundle, target, peer, vcu, fixture, llvm, busybox, log, baseline=False,
            transport_target=None):
    require(digest(pair / 'Image') == IMAGE_SHA, 'use the verified BSP kernel')
    files = dependencies(stage, codec=True)
    split = {}
    for folder, mode in [(target, 'base' if baseline else 'target'),
                         (peer, 'guest-base' if baseline else 'guest'), (vcu, 'guest-base' if baseline else 'guest')]:
        meta = json.loads((folder / 'build.json').read_text())
        require(meta['image'] == IMAGE_SHA and all(digest(folder / n) == h for n, h in meta['modules'].items()),
                'changed guest inputs')
        if folder == vcu:
            require(meta['vcu'] == mode and set(meta['modules']) == {'mtk-vcu.ko', 'vcu_peer.ko'},
                    'expected a VCU guest build')
            codec_lab.verify_transport(bundle, vcu, mode)
            if transport_target:
                codec_lab.verify_transport(bundle, transport_target, 'base' if baseline else 'target')
                before, after = (functions(f / codec_lab.VCU) for f in (transport_target, vcu))
                require({n for n in before.keys() | after.keys() if before.get(n) != after.get(n)} ==
                        codec_lab.IOMMU_FUNCTIONS, 'unexpected transport fixture differences')
            names = ['mtk-vcu.ko']
        else:
            require(meta['codec'] == mode and set(meta['modules']) == codec_lab.REFS.keys() and
                    meta['contract'] == codec_lab.verify(bundle, folder, mode), 'wrong codec build')
            names = list(codec_lab.REFS)
        if folder != target:
            for name in names:
                files['lib/modules/' + name] = folder / name
                split[name] = meta['split_btf'][name]
    for name in codec_lab.REFS:
        before, after = functions(target / name), functions(peer / name)
        require(before.items() <= after.items() and 'request' in after.keys() - before.keys(),
                'guest changed production instructions: ' + name)
    script = 'set -eu\n' + ''.join('insmod /' + f + '\n' for f in files) + '''
key=$(cat /sys/class/vcu-test/vcu-test/dev)
mknod /dev/vcu-test c ${key%:*} ${key#*:}
sha256sum /sys/kernel/btf/mtk_vcu /sys/kernel/btf/mtk_vcodec_dec /sys/kernel/btf/mtk_vcodec_enc
echo 7 >/proc/sys/kernel/printk
for bits in 32 64; do
    timeout 50 /client$bits @MODE@ >>/tmp/results || { cat /tmp/results; exit 1; }
done
echo 5 >/proc/sys/kernel/printk
cat /tmp/results
'''.replace('@MODE@', 'control' if baseline else 'legacy')
    with tempfile.TemporaryDirectory(dir=log.parent) as tmp:
        work = Path(tmp).resolve()
        tree = device_tree(fixture, work)
        files.update({p.name: p for p in clients(llvm, work, HERE / 'codec/client.c')})
        text = guest.run(pair / 'Image', tree, busybox, script, files, log, registers=fixture / 'sram.bin',
                         firmware=pair / 'tfa.bin')
    validate(text, split, baseline)
    print('VCU: AArch32 and AArch64, native tables, ' +
          ('BSP timeout and daemon restart' if baseline else 'HiOS format and frame-size tables'))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for key in 'pair stage bundle target peer vcu fixture llvm busybox log'.split():
        parser.add_argument(key, type=Path)
    parser.add_argument('--baseline', action='store_true', help='reproduce the original 0xa100 timeout')
    parser.add_argument('--transport-target', type=Path, help='compare the matching IOMMU-enabled VCU build')
    execute(**vars(parser.parse_args()))
