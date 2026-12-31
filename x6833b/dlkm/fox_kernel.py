#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Pin OrangeFox to complete TEST9 or TEST18 release/build-ID pairs."""
import argparse
from io import BytesIO
from pathlib import Path
import subprocess
import tempfile

from elftools.elf.elffile import ELFFile

import diagnostic_boot
from display_image import TEST19, TEST22, TEST24, TEST25, merged_hash
from drm_image import replace_record
import guest
from pair import KERNEL_ID, IMAGE_SHA, NOTE, REPACK, require, sha
import phone_guest

BSP = '6.12.121-android16-7-4k-x6833b-bsp'
DEBUG = diagnostic_boot.RELEASE.decode()
DEBUG_ID = '16c79b1617f39aced5a731023faea4c5b4a7e09b'
DEBUG_BOOT = '9aa00d1ce3375e9da446f783f3834e66f7eeb1c94b0b7daf79e12a2b5d53f40c'
ORIGINAL = {
    'fox-stage': 'd0b061edd36034bdb1b12f796ecf32df8bad1835e7fb5570c636bc0dfdff39d6',
    'fox-system': '34e42b816609e9bb8d1cc44368c988118994b25c5a30690b2b39a30ccd42e07a',
    'fox-vendor': '1580df90f1837ef9c092241cebcef834bb357769eb2b63fd2970b8fd2d994965',
}
CHECK = '''fox_kernel() {
    local note expected
    case "$(uname -r)" in
        @BSP@) expected=@BSP_ID@ ;;
        @DEBUG@) expected=@DEBUG_ID@ ;;
        *) return 1 ;;
    esac
    note=$(od -An -tx1 -v /sys/kernel/notes 2>/dev/null | tr -d ' \\r\\n' |
           grep -Eo '@NOTE@[0-9a-f]{40}') || return 1
    [ "$note" = "@NOTE@$expected" ]
}'''.replace('@BSP@', BSP).replace('@DEBUG@', DEBUG).replace('@BSP_ID@', KERNEL_ID).replace(
    '@DEBUG_ID@', DEBUG_ID).replace('@NOTE@', NOTE.hex())


def update(records):
    result = records.copy()
    require(records['e3-kernel.release'][1] == (BSP + '\n').encode(), 'changed module release')
    for key, digest in ORIGINAL.items():
        header, data = records[key]
        require(sha(data) == digest, 'wrong TEST19 recovery script: ' + key)
        text = data.decode()
        if key == 'fox-stage':
            old = '[ "$(uname -r)" = "$(cat /e3-kernel.release)" ] || stop_at kernel'
            new = CHECK + f'\n[ "$(cat /e3-kernel.release)" = {BSP} ] && fox_kernel || stop_at kernel'
        else:
            text = text.replace('if [ "$(uname -r)" != ' + BSP + ' ] ||\n   [ "$(getprop',
                                'if [ "$(getprop')
            old = text[text.index('note=$(od '):text.index('# The frozen')]
            require(old.endswith(KERNEL_ID + ' ] || stop unexpected-kernel\n'), 'changed note check')
            new = CHECK + '\nfox_kernel || stop unexpected-kernel\n'
        require(text.count(old) == 1, 'missing recovery guard')
        result[key] = replace_record(header, text.replace(old, new).encode())
    return result


# Use the live Linux kernel notes. A deliberately existing fstab blocks
# stage before discovery. Missing board hardware stops the mapping scripts.
TRIAL = r'''
cp /system/etc/ld.config.txt /linkerconfig/ld.config.txt
export LD_LIBRARY_PATH=/system/lib64
ln -s toybox /system/bin/printf
cat >/system/bin/getprop <<'EOF'
#!/bin/sh
case "$1" in
    ro.bootmode) echo recovery ;;
    ro.boot.slot_suffix) if [ -f /tmp/other ]; then echo _b; else echo _a; fi ;;
    init.svc.recovery) echo running ;;
    *) exit 1 ;;
esac
EOF
cat >/system/bin/setprop <<'EOF'
#!/bin/sh
echo "$*" >>/tmp/fox.props
EOF
chmod 755 /system/bin/setprop
echo sentinel >/system/etc/twrp.fstab
cat /proc/self/mountinfo >/tmp/before
stage() {
    : >/tmp/fox.props
    /system/bin/sh "/$1fox-stage"
    test "$(cat /tmp/fox.props)" = "sys.fox.d.reason $2" || { cat /tmp/fox.props; exit 1; }
    echo "STAGE:$1:$2"
}
mapper() {
    if /system/bin/sh "/$1fox-$side" --protect >/tmp/result; then exit 1; fi
    grep -Fxq "stop=$2" /tmp/result || { cat /tmp/result; exit 1; }
    grep -Fxq 'complete=0' /tmp/result
    echo "MAP:$side:$1:$2"
}
stage bad- kernel
stage '' fstab
cp /e3-kernel.release /tmp/release
echo other >/e3-kernel.release
stage '' kernel
cp /tmp/release /e3-kernel.release
echo bad >/lib/modules/modules.load
stage '' modules
for side in system vendor; do
    mapper bad- unexpected-kernel
    mapper '' unexpected-sd-module
    touch /tmp/other
    mapper '' unexpected-recovery-or-slot
    rm /tmp/other
done
mkdir -p /tmp/mock/mtk_mmc/notes /tmp/tree/soc/mmc@11240000
cp /sd-note /tmp/mock/mtk_mmc/notes/.note.gnu.build-id
mount --bind /tmp/mock /sys/module
mount --bind /tmp/tree /sys/firmware/devicetree/base
cd_gpio=/tmp/tree/soc/mmc@11240000/cd-gpios
for side in system vendor; do
    printf '\000\000\000\110\000\000\000\007\000\000\000\001' >"$cd_gpio"
    mapper '' unexpected-board-dt
    cp /sd-gpio "$cd_gpio"
    mapper '' "no-$side-mapping"
done
umount /sys/firmware/devicetree/base
umount /sys/module
test "$(cat /system/etc/twrp.fstab)" = sentinel
cmp /tmp/before /proc/self/mountinfo
echo FOX-PAIR-OK
'''


def execute(boot, test9, test19, pair, bundle, fixture, busybox, log, candidate, diagnostic=None):
    base = test19.read_bytes()
    require(sha(base) == TEST19 and sha((pair / 'Image').read_bytes()) == IMAGE_SHA,
            'expected TEST19 and BSP kernel')
    image, merged = candidate / 'vendor_boot.img', candidate / 'merged.dtb'
    first = sha(image.read_bytes())
    require(first in (TEST22, TEST24, TEST25) and sha(merged.read_bytes()) == merged_hash(first),
            'expected a pinned OrangeFox trial')
    records = REPACK['unpack'](image.read_bytes())[0]
    expected = update(REPACK['unpack'](base)[0])
    if first in (TEST24, TEST25):
        for name in ('e3-stage.sha256', 'lib/modules/mt6358_battery.ko', 'lib/modules/mtk_battery_manager.ko',
                     'lib/modules/mediatek-drm.ko', 'cek25' if first == TEST25 else 'cek24'):
            expected[name] = records[name]
    if first == TEST25:
        expected['lib/modules/aw862xx_haptic.ko'] = records['lib/modules/aw862xx_haptic.ko']
    require(records == expected, 'unexpected recovery scripts')
    with tempfile.TemporaryDirectory(dir=log.parent) as tmp:
        work = Path(tmp)
        files, setup = phone_guest.recovery_files(boot, test9, None, work, early=False)
        files['vendor_boot_a.img'] = image
        sd = ELFFile(BytesIO(records['lib/modules/mtk-mmc.ko'][1]))
        files['sd-note'] = work / 'sd-note'
        files['sd-note'].write_bytes(sd.get_section_by_name('.note.gnu.build-id').data())
        files['sd-gpio'] = work / 'sd-gpio'
        props = subprocess.check_output(['fdtget', '-tbx', merged, '/soc/mmc@11240000', 'cd-gpios'])
        files['sd-gpio'].write_bytes(bytes(int(n, 16) for n in props.split()))
        kernel, firmware = pair / 'Image', pair / 'tfa.bin'
        if diagnostic:
            require(sha(diagnostic[0].read_bytes()) == DEBUG_BOOT, 'expected TEST18')
            kernel, firmware = diagnostic_boot.guest_inputs(boot, bundle, pair, firmware, files, work, diagnostic)
        for key, (_, data) in records.items():
            if key in ORIGINAL or key in ('e3-kernel.release', 'e3-stage.sha256') or key.startswith('lib/modules/'):
                files[key] = work / Path(key).name
                files[key].write_bytes(data)
            if key in ORIGINAL:
                path = work / ('bad-' + key)
                files[path.name] = path
                path.write_bytes(data.replace((DEBUG_ID if diagnostic else KERNEL_ID).encode(),
                                              (KERNEL_ID if diagnostic else DEBUG_ID).encode()))
        text = guest.run(kernel, fixture / 'lab.dtb', busybox, setup + TRIAL, files, log, timeout=480,
                         registers=fixture / 'sram.bin', firmware=firmware, request_enforcing=bool(diagnostic))
    require(text.count('FOX-PAIR-OK\n') == 1 and text.count('STAGE:') == 4 and text.count('MAP:') == 10,
            'missing OrangeFox checks')
    print(DEBUG if diagnostic else BSP, 'live release and note passed; crossed IDs, bad module, slot and media refused')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for key in 'boot test9 test19 pair bundle fixture busybox log candidate'.split():
        parser.add_argument(key, type=Path)
    parser.add_argument('--diagnostic', nargs=2, type=Path, metavar=('TEST18', 'FIPTOOL'))
    execute(**vars(parser.parse_args()))
