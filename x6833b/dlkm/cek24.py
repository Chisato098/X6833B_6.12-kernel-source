#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Add live gauge and PWM readings to the Android and OrangeFox report."""
import argparse
from pathlib import Path

import cek22
from display_image import TEST22
from pair import require, sha

POWER = r'''g=/sys/class/power_supply/mtk-gauge
gauge='?'
note_hash() {
    sha256sum "/sys/module/$1/notes/.note.gnu.build-id" 2>/dev/null | awk '{print $1}'
}
case "$(note_hash mt6358_battery):$(note_hash mtk_battery_manager)" in
    7cd65aafaa5f9146fbb9c9b28c53b9d956befb40946da8447c4e146216526a5e:cb610b94a4c83d8861bfb1c50fff4382a7739dc590e29bcce5d9035b43fd868b) gauge=TEST23 ;;
    293256e47e55c80ec74b4092a246f12437f720152ee9ce5ec914ad1a820a6476:140b69a1605a6a386b8ddc70deab081d5114d6ee66e4c839e7cae7e07744eed5) gauge=TEST19-22 ;;
esac
echo "Gauge=$gauge 0.1C=$(number "$g/temp") ADC_mV=$(number "$g/battery_temperature_adc_get") VBIF_mV=$(number "$g/bif_voltage_get")"
echo "RT9471: online=$(number /sys/class/power_supply/primary_chg/online) input_uA=$(number /sys/class/power_supply/primary_chg/input_current_limit) CV_uV=$(number /sys/class/power_supply/primary_chg/constant_charge_voltage)"
echo "BL aktual=$(number /sys/class/leds/lcd-backlight/mt_brightness_hw_changed) konektor=$(number /sys/class/leds/lcd-backlight/connector_id)"
'''


def build(source, drm_note):
    require(sha(source) == TEST22, 'expected TEST22 vendor_boot')
    script = cek22.build(source).decode().replace('CEK22', 'CEK24').replace('/tmp/cek22.sh', '/cek24')
    require(len(drm_note) == 64 and bytes.fromhex(drm_note).hex() == drm_note, 'wrong DRM note')
    for key, extra in [('dt=/sys/firmware/devicetree/base/soc', POWER),
                       ("    'aef0c3ffbb5c7a2006866bee7545e02780d987a3772459911ee3d87cc0ebcd78  '*) drm=TEST17 ;;",
                        f"    '{drm_note}  '*) drm=TEST24 ;;\n")]:
        require(script.count(key) == 1, 'changed report template')
        script = script.replace(key, extra + key)
    return script.encode()


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('vendor_boot', type=Path)
    parser.add_argument('drm_note')
    parser.add_argument('output', type=Path)
    args = parser.parse_args()
    data = build(args.vendor_boot.read_bytes(), args.drm_note)
    with args.output.open('xb') as dest:
        dest.write(data)
    print(sha(data), args.output)
