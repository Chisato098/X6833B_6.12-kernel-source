#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Package a source-built X6833B permissive kernel in the original TEST9 boot layout."""
import argparse
import gzip
import json
from pathlib import Path
import runpy
import struct
import subprocess
import tempfile

from build import image_btf
from guest import check_tfa
from pair import (BOOT_SHA, HERE, IMAGE_SHA, SYM_SHA, certificate, check_symvers,
                  require, sha)

BOOT = runpy.run_path(str(HERE.parent / 'recovery/e3/phone_candidate.py'))
DEBUG = b'CONFIG_SECURITY_SELINUX_X6833B_PERMISSIVE=y\n'
CONFIG = '1870a01183f6e7a383e6c0d6a010e30a6757ecd81ba67ee1ddb4fd84f7f4f343'
RELEASE = b'6.12.121-android16-fontain-prjkt'


def config(image):
    start, end = b'IKCFG_ST', b'IKCFG_ED'
    require(image.count(start) == image.count(end) == 1, 'missing or ambiguous kernel config')
    return gzip.decompress(image.split(start)[1].split(end)[0])


def check_config(actual):
    require(actual.count(DEBUG) == 1, 'diagnostic SELinux option missing')
    normalized = actual.replace(DEBUG, b'').replace(b'CONFIG_MODULE_SIG_KEY="certs/x6833b-bsp.pem"',
                                                   b'CONFIG_MODULE_SIG_KEY="certs/signing_key.pem"')
    require(sha(normalized) == CONFIG, 'unexpected config differences from TEST9')


def verify(original, trial, symvers):
    require(sha(original) == BOOT_SHA and sha(symvers) == SYM_SHA, 'expected TEST9 boot and export table')
    head, kernel, ramdisk = BOOT['split_boot'](original)
    new_head, packed, new_ramdisk = BOOT['split_boot'](trial)
    require(head[:8] == new_head[:8] and head[12:] == new_head[12:] and ramdisk == new_ramdisk,
            'only the v4 kernel size and kernel payload may change before AVB')
    payload = BOOT['boot_payload'](original, packed)
    require(trial.startswith(payload), 'unexpected padding or layout')
    image = gzip.decompress(packed)
    reference = gzip.decompress(kernel)
    require(sha(reference) == IMAGE_SHA and b'Linux version ' + RELEASE + b' ' in image,
            'wrong BSP release')
    check_config(config(image))
    require(b'SELinux: X6833B debug kernel: forced permissive mode' in image,
            'missing diagnostic kernel marker')
    abi = check_symvers(image, symvers.decode())
    cert = certificate(image)
    btf = image_btf(image)
    require(btf == image_btf(reference), 'base BTF differs from the TEST9 module bundle')
    report = {'release': RELEASE.decode(), 'boot': sha(trial), 'original_boot': BOOT_SHA, 'Image.gz': sha(packed),
              'Image': sha(image), 'ramdisk': sha(ramdisk), 'certificate': sha(cert),
              'abi': abi, 'btf': sha(btf),
              'kernel_size': len(packed), 'original_kernel_size': len(kernel),
              'cmdline': head[44:1580].rstrip(b'\0').decode(),
              'security': 'Forced permissive. Development key. Restore the original boot after logging.'}
    return image, report


def package(boot, kernel, symvers, avbtool, key, out):
    original = boot.read_bytes()
    require(sha(original) == BOOT_SHA, 'unexpected original boot')
    require(key.is_file() and not key.is_symlink() and not out.exists(), 'use a development key and new output')
    packed = kernel.read_bytes()
    check_config(config(gzip.decompress(packed)))
    with tempfile.TemporaryDirectory(dir=out.parent) as tmp:
        work = Path(tmp) / 'result'
        work.mkdir()
        target = work / 'boot.img'
        target.write_bytes(BOOT['boot_payload'](original, packed))
        BOOT['add_footer'](target, 'boot', len(original), [str(avbtool)], key)
        subprocess.run([avbtool, 'verify_image', '--image', target, '--key', key], check=True)
        image, report = verify(original, target.read_bytes(), symvers.read_bytes())
        require(report['Image.gz'] == sha(packed), 'kernel payload changed')
        (work / 'Image').write_bytes(image)
        (work / 'Image.gz').write_bytes(packed)
        (work / 'verified.json').write_text(json.dumps(report, indent=2) + '\n')
        work.rename(out)
    print(json.dumps(report, indent=2))


def guest_inputs(boot, bundle, pair, firmware, files, work, diagnostic):
    """Use the new boot on the guest's read-only loop and as QEMU's BL33."""
    trial, fiptool = diagnostic
    image, report = verify(boot.read_bytes(), trial.read_bytes(), (bundle / 'vmlinux.symvers').read_bytes())
    print('Diagnostic boot:', report['boot'], 'Image:', report['Image'], flush=True)
    files['boot_a.img'] = trial
    check_tfa(firmware, pair / 'Image')
    rom = firmware.read_bytes()
    # Preserve both virt firmware stages (including the optional SiP model).
    for n, name in enumerate(('bl2.bin', 'bl31.bin')):
        offset, size = struct.unpack_from('<QQ', rom, 0x40000 + 32 + 40*n)
        (work / name).write_bytes(rom[0x40000 + offset:0x40000 + offset + size])
    target = work / 'Image'
    target.write_bytes(image)
    fip = work / 'fip.bin'
    subprocess.run([fiptool, 'create', '--tb-fw', work / 'bl2.bin', '--soc-fw', work / 'bl31.bin',
                    '--nt-fw', target, fip], check=True)
    bios = work / 'virt.bin'
    bios.write_bytes(rom[:0x40000] + fip.read_bytes())
    check_tfa(bios, target)
    return target, bios


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ('boot', 'kernel', 'symvers', 'avbtool', 'key', 'out'):
        parser.add_argument(arg, type=Path)
    package(**vars(parser.parse_args()))
