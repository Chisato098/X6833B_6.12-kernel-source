#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Build the opt-in QEMU SiP model separately from the ordinary negative control."""
import argparse
from pathlib import Path
import shutil
import subprocess
import tempfile

from pair import HERE, IMAGE_SHA, require, sha
from guest import check_tfa


def build(pair, tfa, output):
    image = (pair / 'Image').resolve()
    require(sha(image.read_bytes()) == IMAGE_SHA and not output.exists() and not output.is_symlink(),
            'expected normal pair and a new output')
    check_tfa(pair / 'tfa.bin', image)
    release = tfa.resolve() / 'build/qemu/release'
    with tempfile.TemporaryDirectory(dir=output.parent) as tmp:
        root = Path(tmp).resolve()
        src = root / 'tf-a'
        shutil.copytree(tfa, src, ignore=shutil.ignore_patterns('build', '.git'))
        plat = src / 'plat/qemu/qemu'
        shutil.copyfile(HERE / 'ports/virt_sip.c', plat / 'virt_sip.c')
        with (plat / 'platform.mk').open('a') as f:
            f.write('\nBL31_SOURCES += plat/qemu/qemu/virt_sip.c\n')
        subprocess.run(['make', '-s', '-j4', 'PLAT=qemu', 'QEMU_USE_GIC_DRIVER=QEMU_GICV3',
                        'CROSS_COMPILE=aarch64-linux-gnu-', 'bl31'], cwd=src, check=True)
        fip = root / 'fip.bin'
        subprocess.run([tfa / 'tools/fiptool/fiptool', 'create', '--tb-fw', release / 'bl2.bin',
                        '--soc-fw', src / 'build/qemu/release/bl31.bin', '--nt-fw', image, fip], check=True)
        bios = root / 'virt.bin'
        bios.write_bytes((release / 'bl1.bin').read_bytes().ljust(0x40000, b'\0') + fip.read_bytes())
        check_tfa(bios, image)
        require(sha(bios.read_bytes()) != sha((pair / 'tfa.bin').read_bytes()), 'missing model')
        bios.rename(output)
    print('QEMU ONLY:', sha(output.read_bytes()))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ['pair', 'tfa', 'output']:
        parser.add_argument(name, type=Path)
    build(**vars(parser.parse_args()))
