#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Compare normal and diagnostic kernels using selinuxfs and the TEST17 recovery policy."""
import argparse
from pathlib import Path
import tempfile

import guest
from display_image import TEST17
from pair import IMAGE_SHA, REPACK, require, sha
from phone_guest import recovery_tools

POLICY = 'd0a36a3800197164aaa0700d2c108be6d3351fd52c1f14c006d8801b96fdbd42'

SETUP = '''set -eu
mkdir -p /system/bin /system/lib64 /system/etc /linkerconfig
mknod /dev/zero c 1 5
mknod /dev/urandom c 1 9
'''

COMMON = r'''
cp /system/etc/ld.config.txt /linkerconfig/ld.config.txt
export LD_LIBRARY_PATH=/system/lib64
mount -t selinuxfs selinuxfs /sys/fs/selinux
cd /sys/fs/selinux
mode() {
    actual=$(cat enforce)
    set -- "$1" $(hexdump -n 20 -e '5/4 "%u "' status)
    android=$(/system/bin/toybox getenforce)
    echo "SELINUX:mode=$actual status=$4 sequence=$3 policy=$5 android=$android"
    case "$1:$android" in 1:Enforcing|0:Permissive) ;; *) exit 1 ;; esac
    test "$actual" = "$1" && test "$2" = 1 && test "$4" = "$1" || exit 1
    sequence=$3
    loaded=$5
}
if printf 'bad' > enforce; then exit 1; fi
'''

CONTROL = r'''
mode 1
/system/bin/toybox setenforce 0
mode 0
/system/bin/toybox setenforce 1
mode 1
echo SELINUX:normal-ok
'''

DIAGNOSTIC = r'''
release=$(/system/bin/toybox uname -r)
echo "SELINUX:release=$release"
test "$release" = 6.12.121-android16-fontain-prjkt
test "$(cat /proc/sys/kernel/osrelease)" = "$release"
mode 0
test "$loaded" = 0
dd if=/fox.policy of=load bs=1048576
mode 0
test "$loaded" -gt 0
before=$sequence
/system/bin/toybox setenforce 1
mode 0
test "$sequence" = "$before"
for value in 1 0 1 2; do
    printf '%s' "$value" > enforce
    mode 0
    test "$sequence" = "$before"
done
echo SELINUX:diagnostic-ok
'''


def execute(image, vendor_boot, dtb, busybox, log, control=False):
    raw = vendor_boot.read_bytes()
    require(sha(raw) == TEST17, 'expected TEST17 vendor_boot')
    records = REPACK['unpack'](raw)[0]
    data = records['sepolicy'][1]
    require(sha(data) == POLICY, 'wrong recovery policy')
    require((sha(image.read_bytes()) == IMAGE_SHA) == control, 'wrong uncompressed kernel for test')
    with tempfile.TemporaryDirectory(dir=log.parent) as tmp:
        policy = Path(tmp) / 'fox.policy'
        policy.write_bytes(data)
        files = {'fox.policy': policy}
        tools = recovery_tools(records, Path(tmp), files, ('system/bin/linker64', 'system/bin/toybox',
                                                            'system/etc/ld.config.txt'))
        script = SETUP + tools + COMMON + (CONTROL if control else DIAGNOSTIC)
        text = guest.run(image, dtb, busybox, script, files, log, request_enforcing=True)
    marker = 'SELINUX:normal-ok' if control else 'SELINUX:diagnostic-ok'
    require(marker in text and ' enforcing=1' in text, 'missing SELinux boot or write test')
    marker = 'SELinux: X6833B debug kernel: forced permissive mode'
    require(text.count(marker) == int(not control), 'wrong kernel mode marker')
    if not control:
        require('avc:  denied' in text and ' permissive=1' in text, 'no audited permissive denial')
    print('Normal' if control else 'Forced permissive', sha(image.read_bytes()))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ('image', 'vendor_boot', 'dtb', 'busybox', 'log'):
        parser.add_argument(arg, type=Path)
    parser.add_argument('--control', action='store_true', help='use the original TEST9 Image')
    execute(**vars(parser.parse_args()))
