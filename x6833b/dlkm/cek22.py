#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Build one read-only X6833B report for Android and OrangeFox."""
import argparse
from pathlib import Path

import cek20
from display_image import TEST22
from fox_kernel import CHECK
from pair import HERE, REPACK, require, sha
from stock_guest import FULL

COUNTERS = r'''        /BAT_TEMP_PREV:[0-9]+,BAT_TEMP:[0-9]+,VBIF28:[0-9]+/ {
            samples_fg++; if (/VBIF28:([0-9]|[0-9][0-9])([^0-9]|$)/) low++
        }
        /fgauge:.* uisoc:0 .* algo:0 / {zero_fg++}
        /fgauge:.* algo:1 / {kernel_fg++}
        /healthd: battery l=-1 / {bad_level++}
        /healthd: battery l=-?[0-9]+ v=[0-9]+ t=-/ {cold++}
        lc~/failed|error|timeout|timed out|cannot|denied/ {
            if (lc~/vold|fscrypt|f2fs|sdcard|ufshcd|dm-default-key/) storage++
            if (lc~/aw862|haptic|vibrator/) vib++
            if (lc~/camera|imgsensor|cam_cal|seninf/) camera++
            if (lc~/flashlight|aw36515|torch/) flash++
            if (lc~/pn55|pn54|nfc/) nfc++
            if (lc~/backlight|brightness/) bl++
            if (lc~/rt9471|fuelgauge|fgauge|mtk_charger/) charge++
        }
'''
SUMMARY = '''             print "VBIF28 rendah/sampel=" low+0 "/" samples_fg+0 " daemon-0=" zero_fg+0 " kernel=" kernel_fg+0
             print "Healthd level=-1/neg-C=" bad_level+0 "/" cold+0
             print "Log galat: storage=" storage+0 " daya=" charge+0 " getar=" vib+0 " kamera=" camera+0 " flash=" flash+0 " NFC=" nfc+0 " BL=" bl+0
'''


def build(image):
    require(sha(image) == TEST22, 'use TEST22 vendor_boot')
    original = REPACK['unpack'](image)[0]['cek11'][1]
    script = cek20.build(original).decode().replace('CEK20', 'CEK22').replace('cek20.sh', 'cek22.sh')
    io = (HERE / 'cek22-io.sh').read_text()
    mode = '''case "$(getprop ro.bootmode)" in
    recovery) [ -x /system/bin/recovery ] || exit 1; mode=OrangeFox ;;
    normal|unknown|'') [ "$(getprop sys.boot_completed)" = 1 ] || exit 1; mode=Android ;;
    *) echo 'STOP: mode'; exit 1 ;;
esac
case "$(getprop ro.product.vendor.device)" in
    X6833B|Infinix-X6833B) ;;
    *) case "$(getprop ro.product.device)" in X6833B|Infinix-X6833B) ;; *) echo 'STOP: model'; exit 1 ;; esac ;;
esac
if [ "$(getprop ro.boot.hardware)" != mt6789 ] || [ "$(getprop ro.boot.slot_suffix)" != _a ]; then
    echo 'STOP: perlu X6833B slot a'; exit 1
fi
echo "CEK22 / $mode / slot a"
''' + CHECK + '''
if fox_kernel; then echo 'Kernel=TEST9/18 cocok'; else echo 'Kernel=?'; fi
''' + io + '''
if [ "$mode" = Android ]; then exit 0; fi
'''
    script = script[:script.index('if [ "$(getprop ro.bootmode)')] + mode + script[script.index('led=/sys/class/leds/'):]
    for old, new in [('case "$dlkm" in\n', f'case "$dlkm" in\n    {FULL}) match=TEST22 ;;\n'),
                     ('        {lc=tolower($0)}\n', '        {lc=tolower($0)}\n' + COUNTERS),
                     ('             print "AAL="', SUMMARY + '             print "AAL="')]:
        require(script.count(old) == 1, 'unknown report format')
        script = script.replace(old, new)
    return script.encode()


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('vendor_boot', type=Path)
    parser.add_argument('output', type=Path)
    args = parser.parse_args()
    data = build(args.vendor_boot.read_bytes())
    with args.output.open('xb') as out:
        out.write(data)
    print(sha(data), args.output)
