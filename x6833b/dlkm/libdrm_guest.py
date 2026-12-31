#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Exercise HiOS primary modesetting through the unmodified Android arm64 libdrm."""
import argparse
from pathlib import Path
import re
import subprocess
import tempfile

import board_dt
from build import HERE, digest, module_export_records
from display_image import TARGETS, TEST14
import drm_guest
from drm_lab import DRM, REPLAY
import guest
from pair import REPACK, SYM_SHA, require, sha
from test9_stage import ANDROID, REPORT, check_versions, norm, read_symvers


LIBDRM = 'ef3ca076c60ae0f7828f8895a0b1679da2743ed3516de71e20a6628abdaa5ab2'
PROGRAM = 'libdrm-client'
SCRIPT = '''set -eu
mkdir -p /system/lib64 /system/bin /linkerconfig /dev/dri
mv /ld.config.txt /linkerconfig/
mv /linker64 /libdrm-client /system/bin/
mv /*.so /system/lib64/
export LD_LIBRARY_PATH=/system/lib64
'''
RUN = '''
sha256sum /sys/kernel/btf/x6833b_hrt_test /system/lib64/libdrm.so
dev=$(cat /sys/class/drm/card0/dev)
mknod -m 600 /dev/dri/card0 c ${dev%:*} ${dev#*:}
timeout 30 /system/bin/libdrm-client >/tmp/result || { cat /tmp/result; exit 1; }
cat /tmp/result
rmmod x6833b_hrt_test
test ! -e /sys/module/x6833b_hrt_test
test ! -e /sys/class/drm/card0
echo LIBDRM_UNLOADED
'''


def providers(records, work, bundle, target, replay, baseline):
    """Use the actual first-stage modules in the published order, except for the RAM CRTC."""
    order = records['lib/modules/modules.load'][1].decode('ascii').splitlines()
    require(len(order) == len(set(order)) == 186, 'unexpected early load plan')
    modules = {}
    for name in order:
        require(re.fullmatch(r'[a-zA-Z0-9_+-]+\.ko', name) and norm(name) not in modules,
                'bad or duplicate early module')
        path = work / name
        path.write_bytes(records['lib/modules/' + name][1])
        modules[norm(name)] = REPORT['read_module'](path)
    closure = ANDROID['ordered'](modules, [norm(DRM)])
    keys = [key for key in modules if key in closure]
    require(len(keys) == 33 and keys[-1] == norm(DRM) and ANDROID['ordered'](modules, keys) == keys,
            'unexpected early display closure')
    original, virtual = work / DRM, replay / REPLAY
    # For development, keep the published dependencies fixed and compare all
    # board callbacks against the candidate. Only the negative control runs
    # with the pre-SKIP_CONFIG production .text.
    require(digest(original) == TARGETS[DRM] and
            (drm_guest.code(original) == drm_guest.code(target / DRM)) == baseline and
            module_export_records(original) == module_export_records(target / DRM) == module_export_records(virtual) and
            drm_guest.mode_bytes(work / 'panel-x6833b.ko', 'nt36672e_modes') ==
            drm_guest.mode_bytes(virtual, 'hx_modes'), 'display code, exports or timings differ')
    deps = [modules[key] for key in keys[:-1]]
    nr, errors = check_versions(deps + [REPORT['read_module'](virtual)], read_symvers(bundle / 'vmlinux.symvers'))
    require(nr and not errors, str(errors[:5]))
    return {'lib/modules/' + p.name: p for p in [m.path for m in deps] + [virtual]}


def android_files(records, work, libdrm, ndk, headers):
    """Build for the vendor API level; take the loader and bionic from the paired recovery."""
    require(digest(libdrm) == LIBDRM, 'unexpected Android libdrm')
    program = work / PROGRAM
    subprocess.run([ndk / 'bin/aarch64-linux-android31-clang', '-O2', '-Wall', '-Wextra', '-Werror',
                    '-I', headers, '-I', headers / 'libdrm', HERE / 'drm/libdrm_client.c', libdrm,
                    '-o', program], check=True)
    files = {PROGRAM: program, 'libdrm.so': libdrm}
    paths = ['bin/linker64', 'etc/ld.config.txt']
    paths.extend('lib64/' + n for n in ('libc++.so', 'libc.so', 'libdl.so', 'libm.so', 'ld-android.so'))
    for name in paths:
        path = work / Path(name).name
        path.write_bytes(records['system/' + name][1])
        path.chmod(0o755 if name.startswith('bin/') else 0o644)
        files[path.name] = path
    return files


def validate(text, btf, baseline=False):
    discovery = '22/23 missing=SKIP_CONFIG' if baseline else '23/23 SKIP_CONFIG=0'
    expected = [
        f'LIBDRM_DISCOVERY:master=1 peer=0 caps=2,3,5 modes=120,90,60 crtc={discovery} planes=15x19',
        'LIBDRM_MODESET:rgb332=8 pitch=1080 dim=4096x4096 session=16 um=69170x157560',
        'LIBDRM_PRIMARY:dim=3 rgba=2 retained=1 blank=1 resume=1 buffers=0',
        'LIBDRM_UNLOADED',
    ]
    require(re.findall('^LIBDRM_.*$', text, re.M) == expected and
            btf + '  /sys/kernel/btf/x6833b_hrt_test\n' in text and LIBDRM + '  /system/lib64/libdrm.so\n' in text and
            re.findall('KMS_HRT:.*', text) == ['KMS_HRT:applied=0 released=0 errors=0'] and
            re.findall('KMS_SYNC:.*', text) == ['KMS_SYNC:presented=0 matrices=0 blanks=1 resumes=1'] and
            re.findall('KMS_SYNC_STOP:.*', text) == ['KMS_SYNC_STOP:sessions=1 timelines=34 pending=0 freed=0'] and
            re.findall('KMS_STOP:.*', text) == ['KMS_STOP:buffers=0'] and
            not re.search('X6833B-LAB-FAIL|LIBDRM_FAIL|Unknown symbol|disagrees about version|invalid module format|Call trace:|'
                          'CANNOT LINK EXECUTABLE|module verification failed|wrong fbdc input', text, re.I),
            'Android display replay, identities or teardown failed')


def execute(pair, bundle, target, replay, fixture, vendor_boot, merged, libdrm, ndk, headers, busybox, log,
            baseline=False):
    image = vendor_boot.read_bytes()
    require(sha(image) == TEST14 and digest(merged) == board_dt.MERGED and
            digest(bundle / 'vmlinux.symvers') == SYM_SHA, 'need the TEST14 image, merged DT and matching symbols')
    records = REPACK['unpack'](image)[0]
    virtual = drm_guest.check_builds(pair, bundle, target, replay, True, True)
    with tempfile.TemporaryDirectory(dir=log.parent) as tmp:
        work = Path(tmp).resolve()
        files = providers(records, work, bundle, target, replay, baseline)
        script = SCRIPT + ''.join('insmod /' + name + (' modeset=1' if name.endswith('/' + REPLAY) else '') + '\n'
                                  for name in files) + RUN
        if baseline:
            script = script.replace('/libdrm-client >', '/libdrm-client baseline >')
        files.update(android_files(records, work, libdrm, ndk, headers))
        dtb = work / 'kms.dtb'
        drm_guest.kms_tree(fixture / 'lab.dtb', merged, dtb)
        text = guest.run(pair / 'Image', dtb, busybox, script, files, log,
                         registers=fixture / 'sram.bin', firmware=pair / 'tfa.bin')
    validate(text, virtual['split_btf'][REPLAY], baseline)
    print('Android libdrm: master, three modes, 15 planes, RGB332, premultiplied dim layer, blank/resume')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ('pair', 'bundle', 'target', 'replay', 'fixture', 'vendor_boot', 'merged', 'libdrm',
                'ndk', 'headers', 'busybox', 'log'):
        parser.add_argument(arg, type=Path)
    parser.add_argument('--baseline', action='store_true', help='expect missing SKIP_CONFIG on TEST14')
    execute(**vars(parser.parse_args()))
