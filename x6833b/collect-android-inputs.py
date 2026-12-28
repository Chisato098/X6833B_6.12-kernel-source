#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Read boot/DLKM inputs over an already-authorized root recovery ADB connection.

No remote writes, mounts, remounts, root requests or flashing. No userdata,
metadata, persist, NVRAM, serial numbers, credentials or private logs are read.
The resulting directory contains proprietary ROM files: keep it private.
"""
import argparse
import hashlib
import json
from pathlib import Path
import re
import shlex
import subprocess


PARTITIONS = ('boot', 'vendor_boot', 'dtbo', 'vbmeta', 'vbmeta_system', 'vbmeta_vendor',
              'vendor_dlkm', 'odm_dlkm')
CONFIGS = ('etc/fstab.mt6789', 'etc/init.insmod.mt6789.cfg', 'bin/init.insmod.sh',
           'etc/init/hw/init.mt6789.rc', 'etc/init/hw/init.mtkgki.rc',
           'etc/init/init.tranlog.rc', 'etc/init/init.tranlogconfig.rc',
           'etc/ueventd.rc', 'etc/selinux/vendor_file_contexts', 'build.prop',
           'lib/modules/modules.load', 'lib/modules/modules.dep',
           'lib/modules/modules.alias', 'lib/modules/modules.softdep')
PROPERTIES = ('ro.product.device', 'ro.product.vendor.device', 'ro.boot.slot_suffix',
              'ro.build.version.release', 'ro.build.version.security_patch',
              'ro.vendor.build.version.release', 'ro.vendor.build.security_patch',
              'ro.build.fingerprint', 'ro.vendor.build.fingerprint')


def slot_value(value):
    if value not in ('_a', '_b'):
        raise ValueError('the active slot must be reported as _a or _b; refusing to guess')
    return value


def block_path(value):
    if not re.fullmatch(r'/dev/block/(?:dm-[0-9]+|sd[a-z][0-9]+|mmcblk[0-9]+p[0-9]+)', value):
        raise ValueError(f'unexpected resolved block path: {value!r}')
    return value


def partition_limit(name):
    if name in ('vendor_dlkm', 'odm_dlkm'):
        return 1 << 30
    return (16 if name.startswith('vbmeta') else 256) << 20


def image_size(name, sectors):
    if name not in PARTITIONS or not re.fullmatch(r'[1-9][0-9]{0,9}', sectors):
        raise ValueError('invalid partition name or sector count')
    size = int(sectors) * 512
    if size > partition_limit(name):
        raise ValueError(f'{name}: unexpectedly large input ({size} bytes)')
    return size


class Adb:
    def __init__(self, executable, serial):
        self.args = [executable] + (['-s', serial] if serial else []) + ['exec-out']

    def read(self, command):
        return subprocess.check_output(self.args + [command], timeout=30).decode().strip()

    def save(self, command, dest, size, exact=True):
        partial = dest.with_name(dest.name + '.partial')
        with partial.open('xb') as output:
            subprocess.run(self.args + [command], stdout=output, check=True, timeout=300)
        actual = partial.stat().st_size
        if actual > size or (exact and actual != size):
            raise ValueError(f'{dest.name}: incomplete/unexpected input, retained as .partial')
        dest.parent.mkdir(parents=True, exist_ok=True)
        partial.rename(dest)
        checksum = hashlib.sha256()
        with dest.open('rb') as stream:
            for chunk in iter(lambda: stream.read(1 << 20), b''):
                checksum.update(chunk)
        return {'bytes': actual, 'sha256': checksum.hexdigest()}


def capture(adb, out):
    if adb.read('id -u') != '0':
        raise ValueError('use an already-authorized root recovery; no adb root/su is requested')
    recovery = adb.read('if [ -x /sbin/recovery ] || [ -x /system/bin/recovery ]; then echo yes; fi')
    if recovery != 'yes':
        raise ValueError('recovery executable not found; refusing to collect on a live Android boot')
    if adb.read('getprop ro.bootmode') not in ('recovery', '2'):
        raise ValueError('ro.bootmode does not report recovery; refusing a live Android capture')
    props = {name: adb.read('getprop ' + shlex.quote(name)) for name in PROPERTIES}
    if not any('X6833B' in props[name] for name in ('ro.product.device', 'ro.product.vendor.device')):
        raise ValueError('device properties do not identify X6833B')
    slot = slot_value(props['ro.boot.slot_suffix'])
    sources = {}
    for name in PARTITIONS:
        candidates = [f'/dev/block/mapper/{name}{slot}', f'/dev/block/by-name/{name}{slot}']
        script = 'for p in ' + ' '.join(map(shlex.quote, candidates)) + '; do '
        script += 'if [ -b "$p" ]; then readlink -f "$p"; break; fi; done'
        device = block_path(adb.read(script))
        sectors = adb.read('cat /sys/class/block/' + Path(device).name + '/size')
        sources[name] = (device, image_size(name, sectors))
    out.mkdir(mode=0o700, parents=False, exist_ok=False)
    manifest = {'purpose': 'Private, read-only X6833B ROM integration inputs. Not a flash package.',
                'slot': slot, 'properties': props, 'files': {}}
    for name, (device, size) in sources.items():
        filename = name + slot + '.img'
        manifest['files'][filename] = dict(adb.save('cat ' + shlex.quote(device), out / filename, size),
                                           source=device)
        print(f'{filename}: {size} bytes', flush=True)
    mounts = adb.read('cat /proc/mounts').splitlines()
    root = None
    for candidate in ('/vendor_root', '/vendor'):
        for line in mounts:
            fields = line.split()
            if (len(fields) >= 4 and fields[1] == candidate and fields[0].startswith('/dev/block/')
                    and fields[2] in ('erofs', 'ext4') and 'ro' in fields[3].split(',')):
                root = candidate
                break
        if root:
            break
    if root:
        (out / 'vendor').mkdir(mode=0o700)
        for name in CONFIGS:
            path = root + '/' + name
            if adb.read('if [ -f ' + shlex.quote(path) + ' ]; then echo yes; fi') != 'yes':
                continue
            dest = out / 'vendor' / name
            dest.parent.mkdir(mode=0o700, parents=True, exist_ok=True)
            manifest['files']['vendor/' + name] = dict(
                adb.save('cat ' + shlex.quote(path), dest, 8 << 20, exact=False), source=path)
    else:
        print('Vendor is not already mounted read-only; configuration files were not collected.')
    (out / 'manifest.json').write_text(json.dumps(manifest, indent=2) + '\n')
    print(f'Private inputs saved to {out}. No phone writes or mounts were performed.')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path, help='new local directory, keep private')
    parser.add_argument('--adb', default='adb')
    parser.add_argument('--serial', help='explicitly select a connected authorized device')
    args = parser.parse_args()
    if args.output.exists() or args.output.is_symlink():
        parser.error('output must not already exist')
    capture(Adb(args.adb, args.serial), args.output)
