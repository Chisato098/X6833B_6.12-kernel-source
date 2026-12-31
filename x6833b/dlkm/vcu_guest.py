#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Exercise both VCU IPI message sizes on all queues, from AArch32 and AArch64."""
import argparse
import json
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

import guest
from pair import HERE, IMAGE_SHA, require, sha
from test9_stage import ANDROID, REPORT, norm


def clients(llvm, work, source=HERE / 'vcu/client.c'):
    src = HERE.parent.parent
    for bits, arch, flags in [(32, 'arm', ['--target=armv7a-linux-gnueabi', '-marm', '-march=armv7-a']),
                              (64, 'arm64', ['--target=aarch64-linux-gnu'])]:
        headers = work / ('headers' + str(bits))
        subprocess.run(['make', '-s', '-j4', '-C', src, 'ARCH=' + arch, f'LLVM={llvm.resolve()}/',
                        f'O={headers}', 'headers'], check=True)
        path = work / f'client{bits}'
        subprocess.run([llvm / 'clang', *flags, '-fno-stack-protector', '-fomit-frame-pointer',
                        '-fno-pic', '-static', '-nostdlib', '-nostdinc', '-Os', '-fuse-ld=lld',
                        '-I', src / 'tools/include/nolibc', '-I', headers / 'usr/include',
                        source, '-o', path], check=True)
        require(path.read_bytes()[4] == bits // 32, 'wrong client bitness')
        yield path


def validate(text, split):
    expected = [f'VCU_PASS:bits={bits} bytes={size} id={channel}'
                for bits in (32, 64) for channel in (1, 2, 3) for size in (88, 72)]
    require([line for line in text.splitlines() if line.startswith('VCU_PASS:')] == expected,
            'incomplete or unexpected VCU exchanges')
    require(not re.search(r'VCU_FAIL|Invalid cmd_number|\[VCU\] Unknown cmd|ack time out|'
                          r'vpud killed IPI fail|X6833B-LAB-FAIL', text), 'VCU runtime error')
    for name in ('mtk-vcu.ko', 'vcu_peer.ko'):
        require(split[name] + '  /sys/kernel/btf/' + norm(name) in text, 'missing runtime BTF: ' + name)


def dependencies(stage, codec=False):
    manifest = json.loads((stage / 'stages.json').read_text())
    selected = {}
    for group in ('vendor_boot', 'vendor_dlkm'):
        for name in manifest[group]:
            rel = f'{group}/lib/modules/{name}'
            require(sha((stage / rel).read_bytes()) == manifest['sha256'][rel], 'modified ' + rel)
            selected[norm(name)] = REPORT['read_module'](stage / rel)
    roots = ['mtk_vcu'] + (['mtk_vcodec_dec', 'mtk_vcodec_enc'] if codec else [])
    order = ANDROID['ordered'](selected, roots)
    require(len(order) == (60 if codec else 26) and order[-1] == roots[-1], 'review VCU provider closure')
    return {'lib/modules/' + selected[k].path.name: selected[k].path for k in order}


def device_tree(fixture, work):
    tree = work / 'ipi.dtb'
    shutil.copyfile(fixture / 'lab.dtb', tree)
    subprocess.run(['fdtput', '-c', tree, '/vcu-test'], check=True)
    for prop, value in [('compatible', 'mediatek-vcu'), ('mediatek,vcuid', 0),
                        ('mediatek,vcuname', 'vcu-test'), ('mediatek,dec-gce-th-num', 0),
                        ('mediatek,enc-gce-th-num', 0), ('x6833b,lab-ipi', 1),
                        ('phandle', 0x6833), ('mediatek,vcu', 0x6833)]:
        kind = 'i' if isinstance(value, int) else 's'
        subprocess.run(['fdtput', '-t', kind, tree, '/vcu-test', prop, str(value)], check=True)
    return tree


def execute(pair, stage, build, fixture, llvm, busybox, log):
    meta = json.loads((build / 'build.json').read_text())
    require(meta.get('vcu') == 'guest' and meta['image'] == IMAGE_SHA == sha((pair / 'Image').read_bytes())
            and set(meta['modules']) == {'mtk-vcu.ko', 'vcu_peer.ko'}, 'use a guest-only VCU build')
    require(all(sha((build / n).read_bytes()) == h for n, h in meta['modules'].items()),
            'guest module changed')
    files = dependencies(stage)
    files.update({'lib/modules/' + n: build / n for n in meta['modules']})
    script = 'set -eu\n' + ''.join('insmod /' + f + '\n' for f in files) + '''
key=$(cat /sys/class/vcu-test/vcu-test/dev)
mknod /dev/vcu-test c ${key%:*} ${key#*:}
sha256sum /sys/kernel/btf/mtk_vcu /sys/kernel/btf/vcu_peer
for bits in 32 64; do
    echo CLIENT:$bits
    timeout 30 /client$bits
done
'''
    with tempfile.TemporaryDirectory(dir=log.parent) as tmp:
        work = Path(tmp).resolve()
        tree = device_tree(fixture, work)
        files.update({p.name: p for p in clients(llvm, work)})
        text = guest.run(pair / 'Image', tree, busybox, script, files, log, registers=fixture / 'sram.bin',
                         firmware=pair / 'tfa.bin')
    validate(text, meta['split_btf'])
    print('VCU: 12/12 exchanges, lengths, rejected IDs, padding, copyback and shutdown OK')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ('pair', 'stage', 'build', 'fixture', 'llvm', 'busybox', 'log'):
        parser.add_argument(arg, type=Path)
    execute(**vars(parser.parse_args()))
