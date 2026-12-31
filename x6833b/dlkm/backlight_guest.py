# SPDX-License-Identifier: GPL-2.0-only
"""Diskless TEST11 checks. All brightness writes and mounts are inside QEMU virt."""
import re
import subprocess

from backlight import CHECK, check_tree
from pair import require


# Physical recovery uses 65 MHz. Put the virtual PWM registers inside the
# reserved 2 MiB SRAM of fixture.py, clear of the log_store descriptor.
VIRTUAL = r'''
    pwm-main-clock {
        compatible = "fixed-clock";
        #clock-cells = <0>;
        clock-frequency = <65000000>;
        phandle = <0x210>;
    };
    pwm-mm-clock {
        compatible = "fixed-clock";
        #clock-cells = <0>;
        clock-frequency = <65000000>;
        phandle = <0x211>;
    };
    soc {
        compatible = "simple-bus";
        #address-cells = <2>;
        #size-cells = <2>;
        ranges;
        disp_pwm0@700d0000 {
            compatible = "mediatek,disp_pwm0", "mediatek,mt6789-disp-pwm";
            reg = <0 0x700d0000 0 0x1000>;
            clocks = <0x210 0x211 0x210>;
            clock-names = "main", "mm", "pwm_src";
            #pwm-cells = <2>;
            phandle = <0x18e>;
        };
        @LED@
    };
'''


def pwm_tree(virt, merged, dest, node):
    def decode(path):
        return subprocess.check_output(['dtc', '-q', '-I', 'dtb', '-O', 'dts', path], text=True)

    check_tree(merged, node)
    root = decode(virt)
    require('model = "linux,dummy-virt";' in root and 'sram@70000000 {' in root,
            'use the reserved virt SRAM')
    led, = re.findall(r'^\t\t' + node + r' \{.*?^\t\t\};', decode(merged), re.M | re.S)
    dts = root[:root.rindex('};')] + VIRTUAL.replace('@LED@', led) + '};\n'
    subprocess.run(['dtc', '-q', '-I', 'dts', '-O', 'dtb', '-o', dest, '-'], input=dts.encode(), check=True)
    require(subprocess.check_output(['fdtget', '-t', 'u', dest, '/soc/' + node + '/backlight', 'pwms']).split()
            == [b'398', b'0', b'39385'], 'virtual PWM provider mismatch')


PWM = '''
cd /
mount -t debugfs none /sys/kernel/debug
led=/sys/class/leds/lcd-backlight
readlink -f "$led/brightness"
test "$(cat "$led/max_brightness")" = 4095
test "$(cat "$led/max_hw_brightness")" = 4095
for level in initial 409 2047 0 1638 4095 1 409; do
    if [ "$level" != initial ]; then echo "$level" >"$led/brightness"; fi
    echo "READBACK:$(cat "$led/brightness")"
    cat /sys/kernel/debug/pwm
done
'''

REPORT = r'''
for c in head strings date; do ln -s toybox /system/bin/$c; done
touch /tmp/other
if /system/bin/sh /cek11 >/tmp/refusal; then exit 1; fi
grep -q '^STOP:' /tmp/refusal
rm /tmp/other
/system/bin/sh /cek11
mkdir -p /data /vendor_root/etc/selinux /tmp/probe/pstore
losetup -r /dev/block/loop2 /data.img
mount -t ext4 -o ro,noload,nodev,nosuid,noexec /dev/block/loop2 /data
echo '/sys/devices/platform/soc/soc:mtk_leds/leds/lcd-backlight/brightness u:object_r:sysfs_backlight_file:s0' >/vendor_root/etc/selinux/vendor_file_contexts
echo '/sys/devices/platform/soc/soc:mtk-leds/leds/lcd-backlight/brightness u:object_r:sysfs:s0' >>/vendor_root/etc/selinux/vendor_file_contexts
mount --bind /tmp/probe /sys/fs
cp /console /sys/fs/pstore/console-ramoops-0
ln -s /console /sys/fs/pstore/dmesg-ramoops-0
printf 'SAMPLE\0boot_progress_enable_screen\0PRIVATE-MESSAGE\0' >/sys/fs/pstore/pmsg-ramoops-0
cat /proc/self/mountinfo >/tmp/mounts
cut -d' ' -f1 /proc/modules >/tmp/modules
/system/bin/sh /cek11
cmp /console /sys/fs/pstore/console-ramoops-0
cmp /tmp/mounts /proc/self/mountinfo
cut -d' ' -f1 /proc/modules >/tmp/after
cmp /tmp/modules /tmp/after
test "$(cat "$led/brightness")" = 409
umount /sys/fs
umount /data
losetup -d /dev/block/loop2
echo REPORT-OK
'''


def reports(work, records):
    files = {k: work / k for k in (CHECK, 'console', 'data.img')}
    files[CHECK].write_bytes(records[CHECK][1])
    files['console'].write_text('''[DISP] X6833B HRT: legacy bytes=168 primary=1 idx=12 weight=400
[DISP] X6833B legacy AAL: received 5.10 backlight parameters
[DISP] X6833B legacy cmd=0xc0a86445 status=-22
[DISP] X6833B legacy cmd=0xc0886445 status=-95
[DISP]mtk_drm_crtc_mode_check++ from 0 to 2
[DISP]mtk_drm_crtc_mode_check++ from 2 to 2
[DISP][E] cmdq timeout, crtc id:0
init: Service 'vendor.hwcomposer-2-3' (pid 1) received signal 11
init: Service 'surfaceflinger' (pid 2) received signal 9
avc: denied { read write } name="brightness" scontext=u:r:mtk_hal_light:s0 PRIVATE-MESSAGE
''')
    data = work / 'data'
    records_dir = data / 'system/dropbox'
    records_dir.mkdir(parents=True)
    (records_dir / 'SYSTEM_BOOT@1.txt').write_text('PRIVATE-MESSAGE')
    tomb = data / 'tombstones'
    tomb.mkdir()
    for i, name in enumerate(('android.hardware.graphics.composer@2.3-service', 'surfaceflinger', 'PRIVATE-MESSAGE')):
        (tomb / f'tombstone_{i:02}').write_text(f'Cmdline: /vendor/bin/{name}\nsignal 11 (SIGSEGV)\n'
                                                 'backtrace:\nPRIVATE-MESSAGE\n')
    (tomb / 'tombstone_03').symlink_to('/console')
    subprocess.run(['mke2fs', '-qt', 'ext4', '-F', '-m0', '-d', data, files['data.img'], '16M'], check=True)
    return files


def check_pwm(text, node, display=False):
    values = [1638, 409, 2047, 0, 1638, 4095, 1, 409]
    physical = [2 if display and v == 1 else v for v in values]
    found = re.findall(r'pwm-0\s+\(lcd-backlight +\): requested (enabled )?period: (\d+) ns duty: (\d+) ns', text)
    require([int(v) for v in re.findall(r'^READBACK:(\d+)$', text, re.M)] == values and
            f'/sys/devices/platform/soc/soc:{node}/leds/lcd-backlight/brightness\n' in text and
            found == [('enabled ' if v else '', '39385', str(v * 39385 // 4095)) for v in physical],
            'unexpected LED path, readback or PWM state')
    if display:
        check_pulses(text, [v for v in physical if v])


def check_pulses(text, levels=None):
    """Check the provider's quantized 65 MHz widths, beyond the PWM core's cached ns."""
    writes = re.findall(r'mtk_disp_pwm_apply rate\[3dfd240\] clk_div\[0\] div\[3b9aca00\] '
                        r'high_width\[(\d+)\] value\[(\d+)\] period\[2559\]', text)
    widths = [int(w) for w, _ in writes]
    require(len(writes) == text.count('mtk_disp_pwm_apply rate[') and 1 in widths and
            all(0 < int(w) <= 2560 and int(v) == ((int(w) << 16) | 2559) for w, v in writes),
            'missing or invalid 65 MHz PWM pulse')
    if levels is not None:
        require(widths == [v * 39385 // 4095 * 65 // 1000 for v in levels],
                'unexpected MT6789 high widths')


def check_report(text, display=False, atomic=False, afbc=False):
    expected = ['ROM: vendor_root tidak terbaca', 'Konsol sebelumnya: kosong', '/data belum terpasang. Lewati.',
                'ROM: mtk_leds=1 mtk-leds=0', 'console-ramoops-0: HRT=1 err=0 -22=1 -95=1',
                'HWC=1 SF=1 BL-denied=1 panic=0', 'mode=0>2 disp-err=1 boot-tag=0',
                'pmsg-ramoops-0: HRT=0 err=0 -22=0 -95=0', 'mode=? disp-err=0 boot-tag=1', 'REPORT-OK']
    lines = text.splitlines()
    identity = ('TEST17' if afbc else 'TEST15' if atomic else 'TEST13') + ' LED=TEST12' if display else 'TEST10'
    if display:
        expected += ['AAL=1', 'AAL=0']
    require(all(lines.count(line) == 1 for line in expected) and
            lines.count('Recovery: mtk_leds BL=409 DRM=' + identity) == 2 and
            all(re.search('^' + key + r'=(?:\?|\d+)' + suffix + '$', text, re.M)
                for key, suffix in [('BOOT', ''), ('HWC', ' signal=11'), ('SF', ' signal=11')]) and
            not any(s in text for s in ('dmesg-ramoops-0:', 'PRIVATE-MESSAGE', 'tombstone_0', 'SYSTEM_BOOT@')),
            'incomplete or unfiltered recovery report')
