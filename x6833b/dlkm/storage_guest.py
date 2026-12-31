#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Exercise Android and OrangeFox F2FS options with scratch files only.

No physical disks, phone files, encryption keys or OEM services are used.
This checks filesystem compatibility, not volume discovery or decryption.
"""
import argparse
from pathlib import Path
import re
import subprocess
import tempfile

import diagnostic_boot
from display_image import TEST19, TEST24, TEST25
import guest
from pair import HERE, REPACK, require, sha

FSTABS = {
    'first_stage_ramdisk/fstab.mt6789': '427a4768fcc7ee199dd016e3e942f64434b6cfb5614445b7f52cc3c409b0338a',
    'fox-ready.fstab': '07badab093dedefb8abae5dbb4aa81c6b8938863da3447c49419040be8774193',
}


def options(records):
    result = []
    for name, digest in FSTABS.items():
        data = records[name][1]
        require(sha(data) == digest, 'unexpected fstab: ' + name)
        row, = [line.split() for line in data.decode().splitlines() if ' /data ' in line]
        path, target, fs, flags, manager = row
        require(path == ('/dev/block/fox-d-view' if result else '/dev/block/by-name/userdata') and
                target == '/data' and fs == 'f2fs' and re.fullmatch('[a-z0-9_,=]+', flags) and
                'inlinecrypt' in flags.split(',') and 'fileencryption=' in manager and
                'keydirectory=/metadata/vold/metadata_encryption' in manager, 'unexpected userdata option')
        result.append(flags)
    android, fox = result
    require(android.replace(',discard,', ',nodiscard,') == fox and android != fox, 'wrong discard policy')
    return android, fox


SCRIPT = r'''set -eu
test "$(tr -d '\000' </proc/device-tree/model)" = linux,dummy-virt
test ! -e /dev/block/by-name/userdata
mount -t tmpfs -o size=224m none /tmp
mkdir -p /data /mnt/media_rw/SAMPLE
insmod /tran_rhi.ko
insmod /atomic_info.ko
stats=/proc/tran_atomicinfo/atomicinfo_show
grep -Fxq 'fs_free_rom=0' "$stats"
cp /data.f2fs /tmp/gc-sample
cp /card.exfat /tmp/sd-sample
mknod /dev/loop0 b 7 0
losetup /dev/loop0 /tmp/gc-sample
# Use a separate LFS pass for foreground GC and synchronous FITRIM. The
# Android discard setting queues work and returns zero bytes to FITRIM.
mount -t f2fs -o mode=lfs,nodiscard,background_gc=off /dev/loop0 /data
grep -Eq '^fs_free_rom=[1-9][0-9]*$' "$stats"
/gc_client create
grep -Eq '^fs_fg_gc=[1-9][0-9]*$' "$stats"
umount /data
grep -Fxq 'fs_free_rom=0' "$stats"
mount -t f2fs -o @ANDROID@ /dev/loop0 /data
grep -q '^/dev/loop0 /data f2fs rw,' /proc/mounts
/gc_client verify
cp /gc_client /data/from-android
sync
umount /data
mount -t f2fs -o @FOX@ /dev/loop0 /data
grep -q '^/dev/loop0 /data f2fs rw,' /proc/mounts
/gc_client verify
cmp /gc_client /data/from-android
umount /data
losetup -d /dev/loop0
rmmod atomic_info
rmmod tran_rhi
echo STORAGE-F2FS-OK
card=/mnt/media_rw/SAMPLE
losetup /dev/loop0 /tmp/sd-sample
mount -t exfat -o nosuid,nodev,noexec /dev/loop0 "$card"
cp /gc_client "$card/Test file.bin"
sync
umount "$card"
mount -t exfat -o ro,nosuid,nodev,noexec /dev/loop0 "$card"
cmp /gc_client "$card/Test file.bin"
grep -q '^/dev/loop0 /mnt/media_rw/SAMPLE exfat ro,' /proc/mounts
umount "$card"
losetup -d /dev/loop0
umount /tmp
echo STORAGE-EXFAT-OK
'''


def execute(boot, diagnostic, vendor_boot, pair, bundle, virt, busybox, fiptool, f2fs, exfat, log):
    image = vendor_boot.read_bytes()
    require(sha(image) in (TEST19, TEST24, TEST25), 'unexpected vendor_boot')
    records = REPACK['unpack'](image)[0]
    android, fox = options(records)
    script = SCRIPT.replace('@ANDROID@', android).replace('@FOX@', fox)
    with tempfile.TemporaryDirectory(dir=log.parent) as tmp:
        work = Path(tmp).resolve()
        files = {}
        for name in ('atomic_info.ko', 'tran_rhi.ko'):
            files[name] = work / name
            files[name].write_bytes(records['lib/modules/' + name][1])
        for name, size, cmd in [('data.f2fs', 128, [f2fs, '-q', '-t', '0', '-O',
                               'encrypt,extra_attr,quota,project_quota,verity,inode_checksum,sb_checksum']),
                               ('card.exfat', 32, [exfat])]:
            files[name] = work / name
            with files[name].open('xb') as fp:
                fp.truncate(size << 20)
            subprocess.run([*cmd, files[name]], check=True, stdout=subprocess.DEVNULL)
        files['gc_client'] = work / 'gc_client'
        subprocess.run(['aarch64-linux-gnu-gcc', '-Os', '-static', '-Wall', '-Wextra', '-Werror',
                        HERE / 'ports/gc_client.c', '-o', files['gc_client']], check=True)
        kernel, firmware = diagnostic_boot.guest_inputs(boot, bundle, pair, pair / 'tfa.bin', files, work,
                                                         (diagnostic, fiptool))
        text = guest.run(kernel, virt / 'lab.dtb', busybox, script, files, log, timeout=480,
                         registers=virt / 'sram.bin', firmware=firmware, request_enforcing=True)
    require(all(text.count(n + '\n') == 1 for n in ('STORAGE-F2FS-OK', 'STORAGE-EXFAT-OK',
                'GC-DATA:create 16777216')) and text.count('GC-DATA:verify 16777216\n') == 2 and
            re.search(r'^GC-TRIM:[1-9]\d*$', text, re.M), 'incomplete filesystem check')
    print('TEST18: Android/OrangeFox F2FS flags, 16 MiB, GC, trim, atomic_info and exFAT remount passed')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for key in 'boot diagnostic vendor_boot pair bundle virt busybox fiptool f2fs exfat log'.split():
        parser.add_argument(key, type=Path)
    execute(**vars(parser.parse_args()))
