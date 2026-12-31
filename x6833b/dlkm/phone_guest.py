#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the exact TEST2 scripts on TEST9 mksh/toybox in a synthetic virt guest.

Only the four getprop values and block paths are fixtures. The two loop files,
tool binaries, kernel notes, runtime BTF, first stage, and candidate are real.
The guest has no disks, writable phone storage, adbd, or network.
"""
import argparse
import io
import json
from pathlib import Path
import struct
import subprocess
import tempfile

from elftools.elf.elffile import ELFFile
from guest import run
from pair import BOOT_SHA, VENDOR_SHA, REPACK, require, sha
from package import UJI


def ramdisk_toolbox(boot):
    """Read the second toolbox that can win the initramfs symlink collision."""
    require(sha(boot) == BOOT_SHA, 'unexpected Android boot image')
    kernel, ramdisk = struct.unpack_from('<II', boot, 8)
    offset = 4096 + ((kernel + 4095) & ~4095)
    raw = subprocess.check_output(['lz4', '-dcq'], input=boot[offset:offset + ramdisk])
    files = {}
    pos = 0
    while raw[pos:pos + 6] == b'070701':
        header = raw[pos:pos + 110]
        size = int(header[54:62], 16)
        end = pos + 110 + int(header[94:102], 16)
        name = raw[pos + 110:end - 1]
        start = (end + 3) & ~3
        files[name] = raw[start:start + size]
        pos = (start + size + 3) & ~3
    binary = files[b'system/bin/toolbox_ramdisk']
    require(files[b'system/bin/modprobe'] == b'toolbox_ramdisk' and
            sha(binary) == '61c443257c99f083450758c3dac9f0d32dd0ae50f7665efd4aff6c2798428c31',
            'boot modprobe changed')
    return binary


SETUP = '''set -eu
mkdir -p /system/bin /system/lib64 /system/etc /linkerconfig /dev/block/by-name /tmp/class /tmp/device
chmod 700 /tmp/device
for cmd in id uname stat cut grep tr od sha256sum readlink cat dirname cp mktemp rm chmod rmdir; do
    ln -s toybox /system/bin/$cmd
done
ln -s toolbox /system/bin/modprobe
mv /boot-toolbox /system/bin/toolbox_ramdisk
mknod /dev/zero c 1 5
mknod /dev/random c 1 8
mknod /dev/urandom c 1 9
mknod /dev/loop-control c 10 237
for i in 0 1 2 3; do
    minor=$(cut -d: -f2 /sys/block/loop$i/dev)
    mknod /dev/block/loop$i b 7 "$minor"
done
for i in 0 1; do
    part=boot_a
    if [ "$i" = 1 ]; then part=vendor_boot_a; fi
    losetup -r "/dev/block/loop$i" "/$part.img"
    minor=$(cut -d: -f2 /sys/block/loop$i/dev)
    mknod "/dev/block/sdc$i" b 7 "$minor"
    ln -s "/dev/block/sdc$i" "/dev/block/by-name/$part"
    ln -s "/sys/block/loop$i" "/tmp/class/sdc$i"
done
mount --bind /tmp/class /sys/class/block
cat >/system/bin/getprop <<'EOF'
#!/bin/sh
case "$1" in
    ro.bootmode) echo recovery ;;
    ro.product.device) echo Infinix-X6833B ;;
    ro.boot.hardware) echo mt6789 ;;
    ro.boot.slot_suffix) if [ -e /tmp/other ]; then echo _b; else echo _a; fi ;;
    *) exit 1 ;;
esac
EOF
chmod 755 /system/bin/getprop
'''

TEST = '''
cp /system/etc/ld.config.txt /linkerconfig/ld.config.txt
export LD_LIBRARY_PATH=/system/lib64
export PATH=/system/bin:/bin
echo BEGIN-ORANGEFOX
/system/bin/stat -f -c %t /tmp
/system/bin/sh -s </tmp/device/ready.sh
cat /proc/modules | cut -d' ' -f1 >/tmp/before
cd /tmp/device
/system/bin/sh uji.sh
cd /
cat /proc/modules | cut -d' ' -f1 >/tmp/after
cmp /tmp/before /tmp/after
/bin/ln -sf toolbox_ramdisk /system/bin/modprobe
/system/bin/sh /tmp/device/uji.sh --modul
cat /proc/modules | cut -d' ' -f1 >/tmp/after
cmp /tmp/before /tmp/after
echo MODULE-SET-UNCHANGED
test ! -e /sys/block/loop2/loop/backing_file
test -e /sys/block/loop0/loop/backing_file
test -e /sys/block/loop1/loop/backing_file
touch /tmp/other
if /system/bin/sh /tmp/device/uji.sh --modul > /tmp/negative; then exit 1; fi
grep -q '^STOP=slot$' /tmp/negative
rm /tmp/other
echo wrong >>/tmp/device/modul.ram.gz
if /system/bin/sh /tmp/device/uji.sh > /tmp/negative; then exit 1; fi
grep -q '^STOP=hash_archive$' /tmp/negative
echo wrong >/tmp/device/payload.sha256
if /system/bin/sh /tmp/device/uji.sh --modul > /tmp/negative; then exit 1; fi
grep -q '^STOP=hash_manifest$' /tmp/negative
/bin/ln -sf toybox /system/bin/modprobe
if /system/bin/sh /tmp/device/ready.sh > /tmp/negative; then exit 1; fi
grep -q '^STOP=modprobe$' /tmp/negative
set -- /tmp/x6833b-ro.*
test ! -e "$1"
test ! -e /sys/block/loop2/loop/backing_file
echo NEGATIVE-PASS
'''


def recovery_tools(records, work, files, needed):
    """Stage executables and their library closure from a verified recovery."""
    script = ''
    needed = list(needed)
    seen = set()
    while needed:
        name = needed.pop(0)
        if name in seen:
            continue
        seen.add(name)
        key = 'rec-' + Path(name).name
        buf = records[name][1]
        dest = work / key
        dest.write_bytes(buf)
        dest.chmod(0o755 if name.startswith('system/bin/') else 0o644)
        files[key] = dest
        script += f'mv /{key} /{name}\n'
        if name != 'system/bin/recovery' and buf.startswith(b'\x7fELF'):
            section = ELFFile(io.BytesIO(buf)).get_section_by_name('.dynamic')
            needed.extend('system/lib64/' + t.needed for t in section.iter_tags('DT_NEEDED'))
    return script


def recovery_files(boot, vendor_boot, stage, work, extras=(), early=True):
    """Use the original TEST9 executables and their actual library closure."""
    data = vendor_boot.read_bytes()
    require(sha(data) == VENDOR_SHA and sha(boot.read_bytes()) == BOOT_SHA, 'wrong boot pair')
    records = REPACK['unpack'](data)[0]
    files = {'boot_a.img': boot, 'vendor_boot_a.img': vendor_boot}
    extra = work / 'boot-toolbox'
    extra.write_bytes(ramdisk_toolbox(boot.read_bytes()))
    extra.chmod(0o755)
    files['boot-toolbox'] = extra
    needed = ['system/bin/' + n for n in ('linker64', 'sh', 'toybox', 'toolbox', 'awk', *extras)]
    needed += ['system/etc/ld.config.txt', 'test9-check.sh', 'system/bin/recovery']
    script = SETUP + recovery_tools(records, work, files, needed)
    if early:
        manifest = json.loads((stage / 'stages.json').read_text())
        previous = records['lib/modules/modules.load'][1].decode('ascii').splitlines()
        require(manifest['vendor_boot'] == previous, 'different TEST9 order')
        for mod in previous:
            path = 'lib/modules/' + mod
            disk = stage / 'vendor_boot' / path
            require(records[path][1] == disk.read_bytes(), 'modified recovery module')
            files[path] = disk
            script += f'insmod /{path}\n'
    return files, script


def execute(boot, vendor_boot, pair, stage, folder, fixture, busybox, log):
    UJI['validate'](folder)
    with tempfile.TemporaryDirectory(dir=log.parent) as tmp:
        files, script = recovery_files(boot, vendor_boot, stage, Path(tmp))
        for name in UJI['SEND'] + ('ready.sh',):
            files[name] = folder / name
            script += f'mv /{name} /tmp/device/{name}\n'
        text = run(pair / 'Image', fixture / 'lab.dtb', busybox, script + TEST, files, log,
                   timeout=480, registers=fixture / 'sram.bin', firmware=pair / 'tfa.bin')
    text = text.split('BEGIN-ORANGEFOX\n')[-1]
    require(text.count('status=DLKM_TEST2_FS_OK') == 1 and text.count('early_live=186/186') == 2
            and '\nmodprobe=toolbox\n' in text and '\nmodprobe=toolbox_ramdisk\n' in text
            and text.count('status=DLKM_TEST2_MODUL_OK') == 1 and 'MODULE-SET-UNCHANGED' in text
            and text.count('INDEX-PASS 158 modprobe -D') == 2
            and text.count('MODULES-PASS 5 loaded and removed') == 1
            and text.count('PAYLOAD-PASS 162 SHA256') == 2 and text.count('NEGATIVE-PASS') == 1,
            f'incomplete recovery test, see {log}')
    print('TEST9 mksh: read, two toolboxes, five load/unload passes; bad slot, tool, archive and manifest refused')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ('boot', 'vendor_boot', 'pair', 'stage', 'folder', 'fixture', 'busybox', 'log'):
        parser.add_argument(key, type=Path)
    execute(**vars(parser.parse_args()))
