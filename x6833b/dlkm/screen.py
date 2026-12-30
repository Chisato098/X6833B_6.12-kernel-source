#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Build and exercise a single read-only TEST9 screen diagnostic on diskless virt."""
import argparse
import json
from pathlib import Path
import shlex
import struct
import subprocess
import tempfile
import zipfile

from guest import run
from pair import BOOT_SHA, HERE, IMAGE_SHA, VENDOR_SHA, require, sha
from phone_guest import recovery_files

SOURCE = HERE / 'screen'
TEST1 = '7f05c5678010f2b4a45a9dd770ba973a4ca3ffabb0f4c6847e553b2f6a97378e'


def diagnostic():
    base = (HERE / 'check/cek.sh').read_text(encoding='ascii')
    base = base.replace('X6833B-DLKM-CHECK1', 'X6833B-LAYAR2').replace(
        'set -eu\n', 'set -eu\nexport PATH=/system/bin LC_ALL=C\n', 1)
    base = base.replace('# Run over adb shell -T sh -s. No files, mounts or module loads on the phone.',
                        '# TEST9: check identity, then inspect boot evidence and EROFS in a private namespace.')
    child = (SOURCE / 'rom.sh').read_text(encoding='ascii')
    awk = (SOURCE / 'abi.awk').read_text(encoding='ascii')
    require(child.count('@ABI@') == 1, 'missing ABI filter')
    child = child.replace('@ABI@', shlex.quote(awk))
    tail = (SOURCE / 'layar.sh').read_text(encoding='ascii')
    require(tail.count('@ROM@') == 1, 'missing namespace command')
    script = base + '\n' + tail.replace('@ROM@', shlex.quote(child))
    for code in (script, child):
        subprocess.run(['sh', '-n'], input=code.encode('ascii'), check=True)
    return script.encode('ascii')


def sample_elf(bits, instructions):
    """Non-executable fixtures, little-endian ET_DYN with an ARM machine tag."""
    header = struct.pack('<4sBBB9xHHI', b'\x7fELF', bits // 32, 1, 1, 3, 183 if bits == 64 else 40, 1)
    return header.ljust(64, b'\0') + instructions


def fixtures(work, tools):
    tree = work / 'sample'
    for name, content in {
        'etc/selinux/vendor_sepolicy.cil': b'(genfscon sysfs "/devices/platform/soc/soc:mtk_leds/leds/lcd-backlight" (u object_r sysfs_leds ((s0) (s0))))\n',
        'etc/fstab.mt6789': b'vendor_dlkm /vendor_dlkm erofs ro wait,logical\n',
        'etc/init.insmod.mt6789.cfg': b'modprobe|*\nsetprop|vendor.all.modules.ready\n',
        'etc/init/init.stucklogo.rc': b'on property:sys.trans_recovery_reboot=1\n    setprop sys.powerctl reboot,tranRecovery\n',
        'lib64/egl/libGLES_mali.so': b'\x7fELF\x02\0test r32p1-00abc\0',
        'lib64/hw/hwcomposer.mt6789.so': sample_elf(64, struct.pack('<4I', 0x528c88a1, 0x72b81501,
                                                                  0x528c9341, 0x72b80401)),
        'lib/libhwc2.so': sample_elf(32, struct.pack('<7H', 0x460a, 0xf246, 0x4145, 0xf2cc, 0x0188,
                                                     0xf246, 0x419a) + struct.pack('<HH', 0xf2cc, 0x0114)),
        'bin/v3avpud': sample_elf(32, struct.pack('<III', 0xe307160a, 0xe34c1058, 0x40587600)),
        'lib64/libhwc-invalid.so': b'IGNORE' + struct.pack('<I', 0xc1706445),
    }.items():
        path = tree / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(content)
    (tree / 'etc/ueventd.rc').symlink_to('/tmp/must-skip')
    (tree / 'lib64/libhwc-link.so').symlink_to('/tmp/must-skip')
    subprocess.run([tools / 'mkfs.erofs', '-d0', '-T0', '--all-root', work / 'rom.img', tree],
                   check=True, stdout=subprocess.DEVNULL)
    (work / 'console').write_text(
        '[    4.000000] [VCU] Invalid cmd_number 0xc058760a.\n'
        '[    4.000001] [VCU] Invalid cmd_number 0x40587600.\n'
        '[   17.000002] SurfaceFlinger failed fixture-graphics\n'
        '[   17.500002] [DISP] check_disp_info fail\n'
        '[   17.600002] [SCP] scp_timeout_times=3\n'
        '[   17.700002] init: wait_for_prop vendor.all.modules.ready 1\n'
        '[   18.000000] unrelated line MUST-NOT-PRINT\n'
        '[   19.000000] mali failure token=MUST-NOT-PRINT\n'
        '[   54.928266] init: processing action (sys.trans_recovery_reboot=1) from (/system_ext/etc/init/init.stucklogo.rc:19)\n'
        '[   55.015368] avc:  denied  { read write } for name="brightness" scontext=u:r:mtk_hal_light:s0\n')
    # Android packed pmsg header followed by log_id, tid, time, priority and strings.
    msg = b'SurfaceFlinger\0EGL failed fixture-pmsg\0'
    (work / 'pmsg').write_bytes(struct.pack('<cHHHBHiiB', b'l', 19 + len(msg), 1000, 701,
                                            0, 702, 1750000000, 100, 6) + msg)
    return {n: work / n for n in ('rom.img', 'console', 'pmsg')}


PREP = r'''
for c in unshare mount umount ls sed timeout head strings readelf; do ln -s toybox /system/bin/$c; done
cp /system/etc/ld.config.txt /linkerconfig/ld.config.txt
export LD_LIBRARY_PATH=/system/lib64
mkdir -p /tmp/probe-fs/pstore /tmp/class/sdc63 /tmp/leds/lcd-backlight
echo 'lcd-backlight MUST-NOT-PRINT' >/tmp/must-skip
echo 200 >/tmp/leds/lcd-backlight/brightness
echo 4095 >/tmp/leds/lcd-backlight/max_brightness
if [ -d /sys/class/leds ]; then mount --bind /tmp/leds /sys/class/leds; fi
cp /console /tmp/probe-fs/pstore/console-ramoops-0
cp /pmsg /tmp/probe-fs/pstore/pmsg-ramoops-0
mount --bind /tmp/probe-fs /sys/fs
echo 259:47 >/tmp/class/sdc63/dev
echo PARTNAME=super >/tmp/class/sdc63/uevent
for i in 2 3 4; do
    case $i in
        2) name=vendor_dlkm_a; size=73920; src=dlkm.img ;;
        3) name=vendor_a; size=2538136; src=rom.img ;;
        4) name=system_ext_a; size=3500000; src=rom2.img; cp /rom.img /rom2.img
           mknod /dev/block/loop4 b 7 "$(cut -d: -f2 /sys/block/loop4/dev)" ;;
    esac
    losetup -r /dev/block/loop$i /$src
    pair=$(cat /sys/block/loop$i/dev)
    mknod /dev/block/dm-$i b 7 "${pair#*:}"
    d=/tmp/class/dm-$i
    mkdir -p $d/dm $d/slaves
    ln -s /sys/class/block/sdc63 $d/slaves/sdc63
    echo "$name" >$d/dm/name
    echo 0 >$d/dm/suspended
    echo "$size" >$d/size
    echo "$pair" >$d/dev
    echo "$i" >$d/diskseq
done
ln -sf toolbox_ramdisk /system/bin/modprobe
cut -d' ' -f1 /proc/modules >/tmp/mods
cat /proc/self/mountinfo >/tmp/original
echo BEGIN-SCREEN
/system/bin/sh -s </layar2.sh
echo END-SCREEN
cmp /tmp/original /proc/self/mountinfo
cut -d' ' -f1 /proc/modules >/tmp/after
cmp /tmp/mods /tmp/after
cmp /console /sys/fs/pstore/console-ramoops-0
cmp /pmsg /sys/fs/pstore/pmsg-ramoops-0
set -- /tmp/x6833b-layar.*
test ! -e "$1"
touch /tmp/other
if /system/bin/sh /layar2.sh >/tmp/refusal; then exit 1; fi
grep -qx 'STOP=slot' /tmp/refusal
rm /tmp/other
touch /tmp/unmatched
echo 1 >/tmp/class/dm-2/dm/suspended
ln -sf toybox /system/bin/modprobe
/system/bin/sh /layar2.sh >/tmp/partial
grep -qx 'modprobe=unknown' /tmp/partial
grep -qx 'vendor_dlkm_match=unavailable' /tmp/partial
grep -qx 'rom=unconfirmed' /tmp/partial
grep -qx 'status=LAYAR2_SELESAI' /tmp/partial
if grep -Eq '_view=|abi_|vendor_config=' /tmp/partial; then exit 1; fi
cmp /tmp/original /proc/self/mountinfo
echo SCREEN-CLEAN
'''


def exercise(boot, vendor_boot, pair, stage, image, fixture, busybox, tools, log):
    require(sha(image.read_bytes()) == TEST1, 'test with the original TEST1 file')
    with tempfile.TemporaryDirectory(dir=log.parent) as tmp:
        work = Path(tmp)
        files, script = recovery_files(boot, vendor_boot, stage, work, ('logcat',))
        script = script.replace('    ro.bootmode)', '''    sys.fox.d.rom) if [ ! -e /tmp/unmatched ]; then echo matched; fi ;;
    sys.fox.d.system) echo matched ;;
    sys.fox.d.vendor) echo hios-16.3-stable ;;
    ro.bootmode)''')
        files.update(fixtures(work, tools))
        files['dlkm.img'] = image
        files['layar2.sh'] = work / 'layar2.sh'
        files['layar2.sh'].write_bytes(diagnostic())
        text = run(pair / 'Image', fixture / 'lab.dtb', busybox, script + PREP, files, log,
                   timeout=480, registers=fixture / 'sram.bin', firmware=pair / 'tfa.bin')
    verify(text, log)


def verify(text, log):
    checks = ['BEGIN-SCREEN', 'uji=X6833B-LAYAR2', 'modprobe=toolbox_ramdisk', 'vendor_dlkm_match=TEST1',
              'vendor_dlkm_sha256=' + TEST1, 'vcu_get=1,vcu_set=1', 'fixture-graphics', 'fixture-pmsg',
              'console-ramoops-0:avc=', 'console-ramoops-0:reboot=',
              'vendor_dlkm_a:lib/modules/mtk-vcu.ko=1a8efc24ad1e15402b403a04f114157bd91e9f72f18e140c112693c18f492f0c',
              'vendor_dlkm_a_view=ok', 'vendor_a_view=ok', 'system_ext_a_view=ok', 'led_policy=',
              'mali_release=r32p1-00abc', 'elf_class=2', 'boot_rule:1=', 'vendor_config=modprobe|*',
              'console-ramoops-0:drm=', 'console-ramoops-0:scp=', 'console-ramoops-0:modules=',
              'abi_files=4', 'abi_skip=lib64/libhwc-invalid.so,header',
              'abi_file=lib64/hw/hwcomposer.mt6789.so,bits=64', 'abi_file=lib/libhwc2.so,bits=32',
              'status=LAYAR2_SELESAI', 'END-SCREEN', 'SCREEN-CLEAN', 'X6833B-LAB-OK']
    for token in checks:
        require(token in text, f'missing {token} in {log}')
    hints = [line for line in text.splitlines() if line.startswith('abi_hint=')]
    require(sorted(hints) == sorted([
        'abi_hint=MTK_LAYERING_RULE,bytes=168,cmd=0xc0a86445,via=w,count=1',
        'abi_hint=MTK_GET_PANELS_INFO,bytes=32,cmd=0xc020649a,via=w,count=1',
        'abi_hint=MTK_LAYERING_RULE,bytes=136,cmd=0xc0886445,via=thumb,count=1',
        'abi_hint=MTK_GET_PANELS_INFO,bytes=20,cmd=0xc014649a,via=thumb,count=1',
        'abi_hint=VCU_GET,bytes=88,cmd=0xc058760a,via=arm,count=1',
        'abi_hint=VCU_SET,bytes=88,cmd=0x40587600,via=literal,count=1',
    ]), f'unexpected ABI hints in {log}: {hints}')
    require(not any(x in text for x in ('MUST-NOT-PRINT', 'X6833B-LAB-FAIL', 'abi_read=', 'libhwc-link',
                                         'WARNING: CPU', 'Oops:', 'Kernel panic')), 'inspect filtering or guest')
    print('TEST9 mksh: checksums, pstore, ARM/Thumb/AArch64 ABI hints, three private views and refusals OK')


def publish(log, output):
    report = json.loads(log.with_suffix('.inputs.json').read_text())
    verify(log.read_text(errors='replace'), log)
    code = diagnostic()
    require(report['kernel'] == IMAGE_SHA and report['inputs']['layar2.sh'] == sha(code) and
            report['inputs']['boot_a.img'] == BOOT_SHA and report['inputs']['vendor_boot_a.img'] == VENDOR_SHA and
            report['inputs']['dlkm.img'] == TEST1, 'untested script, kernel or input')
    payloads = {'layar2.sh': code, 'BACA-DULU.txt': (SOURCE / 'BACA-DULU.txt').read_bytes()}
    payloads['SHA256SUMS'] = ''.join(f'{sha(b)}  {n}\n' for n, b in payloads.items()).encode('ascii')
    with zipfile.ZipFile(output, 'x') as arc:
        for name, data in payloads.items():
            entry = zipfile.ZipInfo(name, (2026, 12, 30, 17, 30, 0))
            entry.compress_type = zipfile.ZIP_DEFLATED
            entry.external_attr = 0o100644 << 16
            arc.writestr(entry, data)
    with zipfile.ZipFile(output) as arc:
        require(not arc.testzip() and arc.namelist() == list(payloads) and
                all(arc.read(n) == b for n, b in payloads.items()), 'ZIP verification failed')
    digest = sha(output.read_bytes())
    with output.with_suffix('.zip.sha256').open('x') as f:
        f.write(f'{digest}  {output.name}\n')
    print(output.name, output.stat().st_size, digest)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    modes = parser.add_subparsers(required=True)
    for fn, fields in [(exercise, 'boot vendor_boot pair stage image fixture busybox tools log'),
                       (publish, 'log output')]:
        sub = modes.add_parser(fn.__name__)
        for name in fields.split():
            sub.add_argument(name, type=Path)
        sub.set_defaults(fn=fn)
    args = vars(parser.parse_args())
    args.pop('fn')(**args)
