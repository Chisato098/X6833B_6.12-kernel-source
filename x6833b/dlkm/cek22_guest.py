#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Exercise both CEK22 modes on TEST18 using the real recovery shell and tools."""
import argparse
from pathlib import Path
import tempfile

import cek20
import cek22
import diagnostic_boot
from display_image import TEST22, TEST24, merged_hash
import fox_guest
import guest
from pair import REPACK, require, sha
import phone_guest

SETUP = r'''
cp /system/etc/ld.config.txt /linkerconfig/ld.config.txt
export LD_LIBRARY_PATH=/system/lib64
for tool in head strings printf; do ln -s toybox /system/bin/$tool; done
mkdir -p /tmp/mock/leds/lcd-backlight /tmp/mock/power_supply/battery
ln -s /tmp/class /tmp/mock/block
mount --bind /tmp/mock /sys/class
led=/sys/class/leds/lcd-backlight
echo 409 >$led/brightness
b=/sys/class/power_supply/battery
echo 61 >$b/capacity
echo 379 >$b/temp
echo 3911000 >$b/voltage_now
echo -262400 >$b/current_now
echo Discharging >$b/status
echo Good >$b/health
mkdir -p /tmp/fdt/soc/i2c@11015000/nfc_nxp@28
mkdir -p /tmp/fdt/soc/pwrap@10026000/mt6366/mt6358regulator/ldo-vbif28
touch /tmp/fdt/soc/pwrap@10026000/mt6366/mt6358regulator/ldo-vbif28/regulator-always-on
printf 'okay\000' >/tmp/fdt/soc/i2c@11015000/nfc_nxp@28/status
'''

CHECK = r'''
    grep -Fxq 'Kernel=TEST9/18 cocok' /tmp/summary
    grep -Fxq 'Baterai: %=61 0.1C=379 uV=3911000 uA=-262400' /tmp/summary
    grep -Fxq 'DT: VBIF28=1 PN553=1' /tmp/summary
    grep -Fxq 'VBIF28 rendah/sampel=1/2 daemon-0=1 kernel=1' /tmp/summary
    grep -Fxq 'Healthd level=-1/neg-C=1/1' /tmp/summary
    grep -Fxq 'Log galat: storage=1 daya=1 getar=1 kamera=1 flash=1 NFC=1 BL=1' /tmp/summary
'''

ANDROID = r'''
echo PRIVATE >$b/status
echo -12345678901234 >$b/capacity
echo -266 >$b/temp
echo '12PRIVATE' >$b/current_now
cat >/system/bin/getprop <<'EOF'
#!/bin/sh
case "$1" in
    ro.bootmode) echo normal ;;
    ro.product.vendor.device) echo X6833B ;;
    ro.boot.hardware) echo mt6789 ;;
    ro.boot.slot_suffix) if [ -e /tmp/other ]; then echo _b; else echo _a; fi ;;
    sys.boot_completed) echo 1 ;;
    init.svc.fuelgauged) echo running ;;
    *) echo PRIVATE ;;
esac
EOF
/system/bin/sh /cek22.sh >/tmp/summary
grep -Fxq 'CEK22 / Android / slot a' /tmp/summary
grep -Fxq 'Baterai: %=? 0.1C=-266 uV=3911000 uA=?' /tmp/summary
grep -Fxq 'fuelgauged=running' /tmp/summary
if grep -E 'PRIVATE|ramoops|OrangeFox|dlkm|[0-9]{10}' /tmp/summary; then exit 1; fi
touch /tmp/other
if /system/bin/sh /cek22.sh >/tmp/refusal; then exit 1; fi
grep -Fxq 'STOP: perlu X6833B slot a' /tmp/refusal
echo ANDROID-OK
'''

LOG = '''PRIVATE-MESSAGE
BAT_TEMP_PREV:573,BAT_TEMP:2,VBIF28:2
BAT_TEMP_PREV:573,BAT_TEMP:573,VBIF28:2800
fgauge: tmp:-26 soc:0 uisoc:0 vbat:3919 algo:0 gm3:0
fgauge: tmp:37 soc:58 uisoc:61 vbat:3906 algo:1 gm3:0
healthd: battery l=-1 v=3875 t=-26.6 h=2 st=3
vold failed PRIVATE
rt9471 error
aw862 timeout
imgsensor failed
aw36515 error
pn553 failed
backlight denied
X6833B VCU: INIT bytes=28 legacy=1
X6833B VCU: INIT bytes=28 legacy=0
X6833B VCU: stale query channel=1 bytes=40
X6833B VCU: stale query channel=3 bytes=24
'''


def execute(boot, test9, package, dlkm, dtbo, pair, bundle, fixture, busybox, log, diagnostic, fiptool):
    image = package / 'vendor_boot.img'
    tree = package / 'merged.dtb'
    data = image.read_bytes()
    first = sha(data)
    require(first in (TEST22, TEST24) and sha(tree.read_bytes()) == merged_hash(first) and
            sha(dlkm.read_bytes()) == cek22.FULL, 'expected a supported TEST22 vendor_dlkm pair')
    report = 'cek24' if first == TEST24 else 'cek22.sh'
    with tempfile.TemporaryDirectory(dir=log.parent) as tmp:
        work = Path(tmp)
        files, script = phone_guest.recovery_files(boot, test9, None, work, early=False)
        files.update(cek20.fixtures(work, tree, dtbo))
        files.update({'vendor_boot_a.img': image, 'dlkm.img': dlkm})
        extra = verify = ''
        if first == TEST24:
            from io import BytesIO
            from elftools.elf.elffile import ELFFile
            records = REPACK['unpack'](data)[0]
            source = records[report][1]
            require(source == (package / 'cek24.sh').read_bytes(), 'standalone CEK24 differs')
            for n in ('mt6358_battery', 'mtk_battery_manager', 'mediatek-drm'):
                elf = ELFFile(BytesIO(records['lib/modules/' + n + '.ko'][1]))
                files[n] = work / n
                files[n].write_bytes(elf.get_section_by_name('.note.gnu.build-id').data())
                path = '/tmp/notes/' + n.replace('-', '_') + '/notes'
                extra += f'mkdir -p {path}\ncp /{n} {path}/.note.gnu.build-id\n'
            extra += '''mount --bind /tmp/notes /sys/module
g=/sys/class/power_supply/mtk-gauge
mkdir -p "$g"
echo 380 >$g/temp
echo 573 >$g/battery_temperature_adc_get
echo 2800 >$g/bif_voltage_get
echo 408 >$led/mt_brightness_hw_changed
echo 47 >$led/connector_id
'''
            verify = '''    grep -Fxq 'Gauge=TEST23 0.1C=380 ADC_mV=573 VBIF_mV=2800' /tmp/summary
    grep -Fxq 'BL aktual=408 konektor=47' /tmp/summary
    grep -q 'DRM=TEST24 LED=' /tmp/summary
'''
        else:
            source = cek22.build(data)
        for name, data in [(report, source), ('fox', LOG.encode()), ('kpoc', b'PRIVATE\n')]:
            files[name] = work / name
            files[name].write_bytes(data)
        key = '    cmp /tmp/mounts /proc/self/mountinfo'
        checks = fox_guest.CEK20.replace('runcheck lain', '').replace('cek20', 'cek22').replace(
            'CEK20', 'CEK22').replace('TEST20', 'TEST22').replace(key, CHECK + verify + key)
        setup = fox_guest.MAPPING.split('runcheck() {')[0]
        negative = fox_guest.MAPPING[fox_guest.MAPPING.index('echo 1 >$base/dm/suspended'):]
        negative = negative.replace("grep -Fxq 'LK saat ini: 5.10=? 6.12=?' /tmp/result", '')
        checks += '''runcheck() {
    /system/bin/sh /cek22.sh >/tmp/result
    grep -Fxq 'vendor_dlkm_a=?' /tmp/result
    refused=$((refused+1))
}
''' + negative
        kernel, firmware = diagnostic_boot.guest_inputs(boot, bundle, pair, pair / 'tfa.bin', files, work,
                                                         (diagnostic, fiptool))
        trial = script + SETUP + extra + setup + checks + ANDROID
        if first == TEST24:
            trial = trial.replace('/cek22.sh', '/cek24').replace('CEK22', 'CEK24')
            trial = trial.replace('echo PRIVATE >$b/status', '''echo PRIVATE >$g/bif_voltage_get
rm /tmp/notes/mt6358_battery/notes/.note.gnu.build-id
echo PRIVATE >$b/status''').replace('touch /tmp/other', '''grep -Fxq 'Gauge=? 0.1C=380 ADC_mV=573 VBIF_mV=?' /tmp/summary
touch /tmp/other''')
        text = guest.run(kernel, fixture / 'lab.dtb', busybox, trial,
                         files, log, timeout=480, firmware=firmware, registers=fixture / 'sram.bin',
                         request_enforcing=True)
    label = 'CEK24' if first == TEST24 else 'CEK22'
    require(all(text.count(n + '\n') == 1 for n in [label + '-OK', 'MAPPING-REFUSALS:6', 'ANDROID-OK']),
            'incomplete report tests')
    print(label, 'Android and OrangeFox summaries, privacy, mapping refusals and diagnostic kernel OK')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for key in 'boot test9 package dlkm dtbo pair bundle fixture busybox log diagnostic fiptool'.split():
        parser.add_argument(key, type=Path)
    execute(**vars(parser.parse_args()))
