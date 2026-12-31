#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Run the V753 DrmDevice singleton against the MT6789 RAM KMS device."""
import argparse
from pathlib import Path
import re
import subprocess
import tempfile

import board_dt
from build import HERE, digest
from display_image import TEST14, TEST15, TEST17
import drm_guest
from drm_lab import REPLAY
import guest
from libdrm_guest import LIBDRM, providers
from pair import REPACK, SYM_SHA, require, sha
import vendor_runtime

HWC = 'afa90b96a102e2ec80317a4b38525705ba08ab875c1e66ec90002cbae674bd0f'
SESSION = '''
mkdir /dev/dri
id=$(cat /sys/class/drm/card0/dev)
mknod /dev/dri/card0 c ${id%:*} ${id#*:}
sha256sum /sys/kernel/btf/x6833b_hrt_test /vendor/lib64/hwcomposer.mtk_common.so /vendor/lib64/libdrm.so
mv /hwc-client /vendor/bin/
/vendor/bin/hwc-client @ARG@ >/tmp/hwc 2>&1 &
pid=$!
trap 'cat /tmp/hwc; kill -KILL $pid 2>/dev/null || :' EXIT
for i in $(seq 1 200); do
    kill -0 $pid || exit 1
    if grep -q '^HWC_READY:' /tmp/hwc; then break; fi
    usleep 50000
done
grep -q '^HWC_READY:' /tmp/hwc
kill -TERM $pid
status=0
wait $pid || status=$?
test "$status" = 143
trap - EXIT
cat /tmp/hwc
echo HWC_TERM:$status
'''
RUN = SESSION + '''
rmmod x6833b_hrt_test
test ! -e /sys/class/drm/card0
test ! -e /sys/module/x6833b_hrt_test
echo HWC_UNLOADED
'''


def validate_session(text, btf, baseline, unload):
    expected = [f'HWC_PRIMARY:master=1 props={-22 if baseline else 0} planes=15 modes=3',
                *[f'HWC_MODE:{i} 1080x2460 {hz}' for i, hz in enumerate((120, 90, 60))],
                'HWC_FB:dim=1 ccorr=13 linear=1 identity=2048',
                'HWC_READY:session=1 off=1 on=1 destroyed=1', 'HWC_TERM:143']
    if unload:
        expected.append('HWC_UNLOADED')
    require(re.findall('^HWC_.*', text, re.M) == expected and
            btf + '  /sys/kernel/btf/x6833b_hrt_test\n' in text and
            HWC + '  /vendor/lib64/hwcomposer.mtk_common.so\n' in text and
            LIBDRM + '  /vendor/lib64/libdrm.so\n' in text and
            not re.search(r'Fatal signal|Scudo ERROR|Pointer tag for|Aborted|CANNOT LINK EXECUTABLE|'
                          r'X6833B-LAB-FAIL|Unknown symbol|Call trace:|'
                          r'disagrees about version|module verification failed|addfb2 error|HWC_FAIL', text, re.I),
            'unexpected composer discovery, PQ or cleanup')


def validate(text, btf, baseline):
    validate_session(text, btf, baseline, True)
    require(re.findall('KMS_SYNC_STOP:.*', text) == ['KMS_SYNC_STOP:sessions=1 timelines=34 pending=0 freed=0'] and
            re.findall('KMS_SYNC:.*', text) == ['KMS_SYNC:presented=0 matrices=0 blanks=2 resumes=1'] and
            re.findall('KMS_STOP:.*', text) == ['KMS_STOP:buffers=0'] and
            re.findall('KMS_HRT:.*', text) == ['KMS_HRT:applied=0 released=0 errors=0'], 'unexpected KMS cleanup')


def execute(pair, bundle, target, replay, fixture, vendor_boot, merged, ndk, rom, runtime, vndk,
            busybox, log, baseline=False):
    image = vendor_boot.read_bytes()
    require(sha(image) in ((TEST14,) if baseline else (TEST15, TEST17)) and digest(merged) == board_dt.MERGED and
            digest(bundle / 'vmlinux.symvers') == SYM_SHA, 'wrong display trial')
    virtual = drm_guest.check_builds(pair, bundle, target, replay, True, True)
    name = 'mtk_drm_ioctl_ccorr_get_pq_caps'
    require(drm_guest.callback(target / 'mtk_disp_ccorr.o', name) ==
            drm_guest.callback(replay / 'replay_ccorr.o', name), 'wrong PQ capability callback')
    with tempfile.TemporaryDirectory(dir=log.parent) as tmp:
        work = Path(tmp).resolve()
        files = providers(REPACK['unpack'](image)[0], work, bundle, target, replay, sha(image))
        script = 'set -eu\n' + ''.join('insmod /' + n + (' modeset=1' if n.endswith('/' + REPLAY) else '') + '\n'
                                       for n in files)
        script += vendor_runtime.install(work, files, vendor_runtime.HWC, rom, runtime, vndk)
        script += RUN.replace('@ARG@', 'control' if baseline else '')
        program = work / 'hwc-client'
        subprocess.run([ndk / 'bin/aarch64-linux-android31-clang', '-O2', '-Wall', '-Wextra', '-Werror',
                        HERE / 'drm/hwc_client.c', '-ldl', '-o', program], check=True)
        files[program.name] = program
        tree = work / 'hwc.dtb'
        drm_guest.kms_tree(fixture / 'lab.dtb', merged, tree)
        text = guest.run(pair / 'Image', tree, busybox, script, files, log,
                         registers=fixture / 'sram.bin', firmware=pair / 'tfa.bin')
    validate(text, virtual['split_btf'][REPLAY], baseline)
    print('V753 composer: 15 planes, 120/90/60 Hz, dim FB, CCORR 13 bit;',
          'TEST14 property failure reproduced' if baseline else 'all CRTC properties present')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in 'pair bundle target replay fixture vendor_boot merged ndk rom runtime vndk busybox log'.split():
        parser.add_argument(arg, type=Path)
    parser.add_argument('--baseline', action='store_true')
    execute(**vars(parser.parse_args()))
