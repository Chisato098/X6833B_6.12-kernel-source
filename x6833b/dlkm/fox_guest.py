#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the original and revised readiness filters in OrangeFox mksh and awk."""
import argparse
from pathlib import Path
import shlex
import tempfile

import fox_stage
import fox_report
import guest
from pair import IMAGE_SHA, REPACK, VENDOR_SHA, require, sha
import phone_guest

TEE = 'TEE is ready, version: t-base-MTK-A64O-Android-510a-V005-20211207_135001_33932_3a42b [fixture]'
WORLD = 'Start listening to secure world [fixture]'
STH = 'run: Start listening for request from STH2 [fixture]'
READY = 'Daemon running [fixture]'

# Each row is a synthetic snapshot of the same PID's main log. 1 = retry,
# 2 = reject immediately, 0 = ready. No device log or TEE service is needed.
CASES = [
    (1, ()), (1, (TEE,)), (1, (TEE, WORLD)), (1, (TEE, STH)), (1, (TEE, WORLD, STH)),
    (0, (TEE, WORLD, READY)), (0, (TEE, STH, READY)),
    (0, (TEE, WORLD, 'other status', STH, READY)), (0, (TEE, STH, WORLD, READY)),
    (2, (TEE, WORLD, WORLD, READY)), (2, (TEE, STH, STH, READY)),
    (2, (TEE, WORLD, STH, STH, READY)), (2, (TEE, WORLD, STH, WORLD, READY)),
    (2, (TEE, WORLD, READY, STH)), (2, (TEE, STH, READY, WORLD)),
    (2, (TEE, READY, WORLD)), (2, (WORLD, TEE, STH, READY)), (2, (STH, READY)),
    (2, (TEE, TEE, WORLD, READY)), (2, (TEE, STH, READY, READY)),
    (2, (TEE.replace('510a', 'unknown'), WORLD, READY)),
    (2, (TEE, WORLD, READY, 'Enable sfs reformat')), (2, (TEE, 'SFS reformat enabled', STH, READY)),
    (2, (TEE, WORLD, STH, 'opening admin device', READY)),
    (2, (TEE, 'run: Start listening for request from STH20', READY)),
    (2, (TEE, 'error: ' + WORLD, READY)), (2, (TEE, 'Start listening to secure worlds', READY)),
]


def function(stage):
    text = stage.decode()
    start = text.index('daemon_ready() {')
    return text[start:text.index('\n}', start) + 2]


def test_script(original, revised):
    require(fox_stage.update(original) == revised, 'unexpected OrangeFox change')
    # Supply only the process and log inputs; run the exact shell function
    # extracted from the ramdisk, including the original logcat arguments.
    text = '''set -o pipefail
live_pid() {
    [ "$*" = 'mobicore /vendor/bin/mcDriverDaemon' ] && [ "$live" = yes ] || return 1
    echo 702
}
logcat() {
    [ "$*" = '-d -b main -v raw --pid=702 -s TeeMcDaemon:I' ] || return 23
    printf '%s\\n' "$messages"
    return "$logger"
}
check() {
    messages=$2
    live=${3:-yes}
    logger=${4:-0}
    daemon_ready
    rc=$?
    if [ "$rc" != "$1" ]; then echo "FOX-FAIL case=$count got=$rc expected=$1"; exit 1; fi
    count=$((count + 1))
}
count=0
'''
    sample = shlex.quote('\n'.join((TEE, WORLD, STH, READY)))
    text += function(original) + '\ncheck 2 ' + sample + '\necho FOX-OLD:dual-rejected\n'
    text += function(revised) + '\n'
    for status, lines in CASES:
        text += f'check {status} ' + shlex.quote('\n'.join(lines)) + '\n'
    text += f'check 1 {sample} no\ncheck 7 {sample} yes 7\necho FOX-CHECKS:$count\n'
    return text


def checks(work, original, revised):
    path = work / 'fox-checks'
    path.write_text(test_script(original, revised))
    return {'fox-checks': path}, ('ln -s toybox /system/bin/printf\n'
                                  'PATH=/system/bin /system/bin/sh /fox-checks\n')


def validate(text):
    require(text.count('FOX-OLD:dual-rejected\n') == 1 and 'FOX-FAIL' not in text and
             text.count(f'FOX-CHECKS:{len(CASES) + 3}\n') == 1, 'missing recovery filter tests')


# Run the unmodified diagnostic against the release image and a read-only
# loop, then invalidate its synthetic device-mapper metadata one field at a time.
MAPPING = r'''
ln -s toybox /system/bin/timeout
mkdir -p /tmp/class/sdc63 /tmp/class/dm-3/dm /tmp/class/dm-3/slaves /tmp/fdt/sspm@10400000
echo 259:47 >/tmp/class/sdc63/dev
echo PARTNAME=super >/tmp/class/sdc63/uevent
losetup -r /dev/block/loop3 /dlkm.img
dev=$(cat /sys/block/loop3/dev)
mknod /dev/block/dm-3 b 7 "${dev#*:}"
base=/tmp/class/dm-3
ln -s /sys/class/block/sdc63 $base/slaves/sdc63
echo vendor_dlkm_a >$base/dm/name
echo 0 >$base/dm/suspended
echo 73920 >$base/size
echo "$dev" >$base/dev
echo 42 >$base/diskseq
cat >/system/bin/getprop <<'EOF'
#!/bin/sh
case "$1" in
    ro.bootmode) echo recovery ;;
    ro.product.device) echo Infinix-X6833B ;;
    ro.boot.hardware) echo mt6789 ;;
    ro.boot.slot_suffix) echo _a ;;
    sys.fox.d.stage) echo recovery ;;
    sys.fox.d.accepted) echo 1 ;;
    sys.fox.d.reason) echo PRIVATE-MESSAGE ;;
    *) exit 1 ;;
esac
EOF
mount --bind /tmp/fdt /sys/firmware/devicetree/base
sspm=/tmp/fdt/sspm@10400000
printf '\161\007\000\000' >$sspm/sspm_res_ram_start
printf '\000\000\000\000' >$sspm/sspm-res-ram-start
mkdir -p /tmp/probe2/pstore
mount --bind /tmp/probe2 /sys/fs
cp /kpoc /tmp/probe2/pstore/console-ramoops-0
cp /fox /tmp/probe2/pstore/pmsg-ramoops-0
cat /proc/self/mountinfo >/tmp/mounts
cut -d' ' -f1 /proc/modules >/tmp/modules
refused=0
runcheck() {
    /system/bin/sh /cek11 >/tmp/result
    grep -Fxq "vendor_dlkm_a=$1" /tmp/result
    grep -Fxq 'FOX: tahap=recovery siap=1 stop=?' /tmp/result
    if grep -E 'PRIVATE|0x71|71070000|[a-f0-9]{32}' /tmp/result; then exit 1; fi
    cmp /tmp/mounts /proc/self/mountinfo
    cut -d' ' -f1 /proc/modules >/tmp/after
    cmp /tmp/modules /tmp/after
    cmp /kpoc /tmp/probe2/pstore/console-ramoops-0
    cmp /fox /tmp/probe2/pstore/pmsg-ramoops-0
    test "$(cat "$led/brightness")" = 409
    if [ "$1" = '?' ]; then
        refused=$((refused+1))
        echo MAPPING-REFUSED:$refused
    fi
}
runcheck TEST14
grep -Fxq 'LK saat ini: 5.10=1 6.12=0' /tmp/result
grep -Fxq 'Asal=KPOC LED-log=baru modul-err=1 fence=0 stuck=0' /tmp/result
grep -Fxq 'BT-simbol=1' /tmp/result
grep -Fxq 'Mali ok/gagal=1/0 BM=1 SSPM LK/gagal=0/1' /tmp/result
grep -Fxq 'Asal=OrangeFox LED-log=lama modul-err=0 fence=0 stuck=0' /tmp/result
grep -Fxq 'PWM-log=1 nol=0 akhir=255/2560' /tmp/result
grep -Fxq 'CRTC on/off=1/1 KMS-err=0 GPU-err=0' /tmp/result
echo MAPPING-OK
echo 1 >$base/dm/suspended
printf '\001\002\003' >$sspm/sspm_res_ram_start
printf '\000\000\000\000\001' >$sspm/sspm-res-ram-start
runcheck '?'
grep -Fxq 'LK saat ini: 5.10=? 6.12=?' /tmp/result
echo 0 >$base/dm/suspended
echo 73919 >$base/size
runcheck '?'
echo 73920 >$base/size
echo 7:99 >$base/dev
runcheck '?'
echo "$dev" >$base/dev
echo 0 >$base/diskseq
runcheck '?'
echo 42 >$base/diskseq
mkdir -p /tmp/class/dm-7/dm
echo vendor_dlkm_a >/tmp/class/dm-7/dm/name
runcheck '?'
rm /tmp/class/dm-7/dm/name
ln -s /sys/class/block/sdc63 $base/slaves/other
runcheck '?'
umount /sys/fs
umount /sys/firmware/devicetree/base
losetup -d /dev/block/loop3
echo MAPPING-REFUSALS:$refused
'''


CEK20 = r'''
runcheck lain
dt=/tmp/fdt/soc/dispsys_config@14000000
icc=/tmp/fdt/soc/interconnect
mkdir -p "$dt" "$icc" /tmp/class/sdc25
printf '\000\000\000\001' >"$icc/#mtk-interconnect-cells"
cp "$icc/#mtk-interconnect-cells" "$icc/#interconnect-cells"
cp /helper-name /helper-value "$dt/"
losetup -r /dev/block/loop2 /dtbo.img
dtnum=$(cat /sys/block/loop2/dev)
mknod /dev/block/sdc25 b 7 "${dtnum#*:}"
echo "$dtnum" >/tmp/class/sdc25/dev
echo PARTNAME=dtbo_a >/tmp/class/sdc25/uevent
echo 16384 >/tmp/class/sdc25/size
ln -s /dev/block/sdc25 /dev/block/by-name/dtbo_a
check20() {
    /system/bin/sh /cek20.sh >/tmp/summary
    grep -Fxq "MMQoS Linux/MTK=$4" /tmp/summary || { cat /tmp/summary; exit 1; }
    grep -Fxq 'CEK20 / OrangeFox / slot a' /tmp/summary
    grep -Fxq "DT recovery: PQ=$1" /tmp/summary
    grep -Fxq "dtbo_a=$2" /tmp/summary
    grep -Fxq "vendor_dlkm_a=$3" /tmp/summary
    grep -Fxq 'VCU lama/baru/ditolak=1/1/2' /tmp/summary
    if grep -E 'PRIVATE|[a-f0-9]{32}|/data|Riwayat' /tmp/summary; then exit 1; fi
    cmp /tmp/mounts /proc/self/mountinfo
    cmp /fox /tmp/probe2/pstore/pmsg-ramoops-0
    cut -d' ' -f1 /proc/modules >/tmp/after
    cmp /tmp/modules /tmp/after
    test "$(cat "$led/brightness")" = 409
}
check20 relay-TEST19 V753 TEST20 1/1
rm "$icc/#interconnect-cells"
cp /helper-value-pq "$dt/helper-value"
echo 16383 >/tmp/class/sdc25/size
echo 1 >$base/dm/suspended
check20 aktif '?' '?' '?/1'
echo PRIVATE >>"$icc/#mtk-interconnect-cells"
echo 0 >$base/dm/suspended
echo 16384 >/tmp/class/sdc25/size
echo PARTNAME=dtbo_b >/tmp/class/sdc25/uevent
echo PRIVATE >>"$dt/helper-name"
check20 '?' '?' TEST20 '?/?'
echo PARTNAME=dtbo_a >/tmp/class/sdc25/uevent
echo 7:99 >/tmp/class/sdc25/dev
cp /helper-name "$dt/"
echo PRIVATE >>"$dt/helper-value"
check20 '?' '?' TEST20 '?/?'
rm /dev/block/by-name/dtbo_a
losetup -d /dev/block/loop2
echo CEK20-OK
'''


def report_checks(work, test9, records, image, atomic=False, afbc=False, dtbo=None):
    expected = fox_report.VIDEO_DLKM if afbc else fox_report.DLKM
    require(sha(image.read_bytes()) == (fox_report.TEST20 if dtbo else expected),
            'wrong vendor_dlkm for this OrangeFox trial')
    old = REPACK['unpack'](test9.read_bytes())[0]['fox-stage'][1]
    files, script = checks(work, old, records['fox-stage'][1])
    files['dlkm.img'] = image
    files['kpoc'] = work / 'kpoc'
    files['kpoc'].write_text('''PRIVATE-MESSAGE
mtk_rtc_probe, bootmode:8
init: processing action (charger) from (/vendor/etc/init/hw/init.mt6789.rc:76)
[SSPM] Reserved Memory Failed
bt_drv_connac1x: Unknown symbol connsys_log_init (err -2)
leds_mtk led_debug_log(409)
GPU BM init failed (JM), keeping JM active
kbase_platform_device_probe [end] err = 0
''')
    files['fox'] = work / 'fox'
    files['fox'].write_text('''recovery
avc: denied { read } scontext=u:r:recovery:s0 tcontext=u:object_r:bootanim_system_prop:s0
init: Parsing file /vendor/etc/init/init.stucklogo.rc...
leds_mtk led_debug_log(344)
[DISP]CRTC0 hold wakelock mtk_drm_crtc_atomic_resume 12 cnt(1)
[DISP]CRTC0 release wakelock mtk_drm_crtc_suspend 13 cnt(0)
mtk_disp_pwm_apply rate[3dfd240] clk_div[0] div[3b9aca00] high_width[255] value[16714239] period[2559]
mtk_disp_pwm_apply rate[3dfd240] clk_div[0] div[3b9aca00] high_width[42] value[1] period[2559]
PRIVATE-MESSAGE
''')
    mapping = MAPPING
    if atomic:
        with files['fox'].open('a') as log:
            log.write('''[DISP] X6833B OVL: eof=100 size=1080x2460 alpha=255 aen=0 afbc=1 dim=0
[DISP] X6833B OVL: eof=100 size=1080x2460 alpha=0 aen=1 afbc=0 dim=1
[DISP] X6833B OVL: eof=201 size=1080x2460 alpha=255 aen=1 afbc=0 dim=0
vcu ipi 1 ack time out !0
init: Service 'v3avpud' (pid 555) received signal 9
''')
        mapping = mapping.replace('echo MAPPING-OK', '''grep -Fxq 'OVL=3 EOF-naik=1 alfa0=1 AFBC=1 dim=1' /tmp/result
grep -Fxq 'anim-start=0 VCU-timeout=1 vpud-kill=1' /tmp/result
echo MAPPING-OK''')
    if afbc:
        with files['fox'].open('a') as log:
            log.write('''[DISP] X6833B OVL: eof=256 size=1080x2460 alpha=255 aen=0 afbc=1 dim=0 pitch=4352 rows=0/2464 rgba=1 ovl2l=1
[DISP] X6833B OVL: eof=312 size=1080x2460 alpha=255 aen=0 afbc=1 dim=0 pitch=4352 rows=2464/2464 rgba=1 ovl2l=0
''')
        mapping = mapping.replace('runcheck TEST14', 'runcheck TEST16').replace(
            'OVL=3 EOF-naik=1 alfa0=1 AFBC=1 dim=1', 'OVL=5 EOF-naik=3 alfa0=1 AFBC=3 dim=1').replace(
            'echo MAPPING-OK', "grep -Fxq 'VPITCH nol/pulih/valid=1/1/1' /tmp/result\necho MAPPING-OK")
    if dtbo:
        import cek20
        require(afbc and atomic, 'expected the AFBC report')
        files.update(cek20.fixtures(work, work / 'mtk_leds-merged.dtb', dtbo))
        files['cek20.sh'] = work / 'cek20.sh'
        files['cek20.sh'].write_bytes(cek20.build(records['cek11'][1]))
        with files['fox'].open('a') as log:
            log.write('''X6833B VCU: INIT bytes=28 legacy=1
X6833B VCU: INIT bytes=28 legacy=0
X6833B VCU: stale query channel=1 bytes=40
X6833B VCU: stale query channel=3 bytes=24
X6833B VCU: stale query channel=3 bytes=40 PRIVATE
''')
        mapping = mapping.replace('runcheck TEST16', CEK20)
    return files, script + mapping


def validate_reports(text, atomic=False, afbc=False):
    validate(text)
    release = 'TEST17' if afbc else 'TEST15' if atomic else 'TEST14'
    require(text.count('MAPPING-OK\n') == text.count('MAPPING-REFUSALS:6\n') == 1 and
            [s for s in text.splitlines() if s.startswith('MAPPING-REFUSED:')] ==
            [f'MAPPING-REFUSED:{n}' for n in range(1, 7)] and
            text.count('vendor_dlkm_a=?\n') == text.count(release + ' / OrangeFox / slot a\n') == 2 and
            text.count('FOX: tahap=? siap=? stop=-\n') == 2 and
            text.count('Asal=Android LED-log=? modul-err=0 fence=0 stuck=0\n') == 2 and
            'PRIVATE-MESSAGE' not in text, 'incorrect mapping or OrangeFox output')


def execute(boot, test9, pair, fixture, busybox, log):
    require(sha(test9.read_bytes()) == VENDOR_SHA and sha((pair / 'Image').read_bytes()) == IMAGE_SHA,
            'expected the original board inputs')
    original = REPACK['unpack'](test9.read_bytes())[0]['fox-stage'][1]
    with tempfile.TemporaryDirectory(dir=log.parent) as tmp:
        work = Path(tmp)
        files, setup = phone_guest.recovery_files(boot, test9, None, work, early=False)
        inputs, script = checks(work, original, fox_stage.update(original))
        setup += 'cp /system/etc/ld.config.txt /linkerconfig/ld.config.txt\nexport LD_LIBRARY_PATH=/system/lib64\n'
        text = guest.run(pair / 'Image', fixture / 'lab.dtb', busybox, setup + script,
                         files | inputs, log, firmware=pair / 'tfa.bin', registers=fixture / 'sram.bin')
    validate(text)
    print(f'OrangeFox mksh/awk: TEST9 control and {len(CASES) + 2} readiness checks passed')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ('boot', 'test9', 'pair', 'fixture', 'busybox', 'log'):
        parser.add_argument(arg, type=Path)
    execute(**vars(parser.parse_args()))
