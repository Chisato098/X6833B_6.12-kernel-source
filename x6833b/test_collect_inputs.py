# SPDX-License-Identifier: GPL-2.0-only
from pathlib import Path
import contextlib
import hashlib
import io
import json
import runpy
import tempfile
import unittest


COLLECT = runpy.run_path(str(Path(__file__).with_name('collect-android-inputs.py')))


class InputCaptureTest(unittest.TestCase):
    def test_only_known_slots_and_block_paths(self):
        for slot in ['_a', '_b']:
            self.assertEqual(COLLECT['slot_value'](slot), slot)
        for slot in ['', 'a', '_c', '_a;reboot', '_a\n']:
            with self.assertRaises(ValueError):
                COLLECT['slot_value'](slot)
        for path in ['/dev/block/dm-4', '/dev/block/sdc19', '/dev/block/mmcblk0p17']:
            self.assertEqual(COLLECT['block_path'](path), path)
        for path in ['/data/file', '/dev/block/sdc', '/dev/block/dm-4\n/dev/block/dm-5',
                     '/dev/block/../userdata', '/dev/block/dm-4;reboot']:
            with self.assertRaises(ValueError):
                COLLECT['block_path'](path)

    def test_partition_bounds(self):
        self.assertEqual(COLLECT['image_size']('boot', '131072'), 64 << 20)
        for name, size in [('userdata', '1'), ('boot', '0'), ('boot', '-1'),
                           ('vbmeta', '999999999'), ('vendor_dlkm', '9999999999')]:
            with self.subTest(name=name, size=size), self.assertRaises(ValueError):
                COLLECT['image_size'](name, size)
        self.assertFalse(set(COLLECT['PARTITIONS']) & {'userdata', 'metadata', 'persist', 'nvram', 'nvdata'})

    def test_capture_with_a_read_only_recovery_fixture(self):
        class Recovery:
            def read(self, command):
                if command == 'id -u':
                    return '0'
                if command.startswith('getprop '):
                    key = command.split()[1]
                    if key == 'ro.bootmode':
                        return 'recovery'
                    return '_a' if key == 'ro.boot.slot_suffix' else 'X6833B'
                if command.startswith('if [ -x '):
                    return 'yes'
                if command.startswith('for p in '):
                    return '/dev/block/sdc19'
                if command.startswith('cat /sys/class/block/'):
                    return '8'
                if command == 'cat /proc/mounts':
                    return '/dev/block/dm-2 /vendor_root erofs ro,relatime 0 0'
                if command.startswith('if [ -f '):
                    return 'yes' if '/etc/fstab.mt6789 ' in command else ''
                raise AssertionError('unexpected remote command: ' + command)

            def save(self, command, dest, size, exact=True):
                if command != 'cat /dev/block/sdc19' and command != 'cat /vendor_root/etc/fstab.mt6789':
                    raise AssertionError('unexpected remote read: ' + command)
                data = bytes(size) if exact else b'synthetic fstab\n'
                dest.write_bytes(data)
                return {'bytes': len(data), 'sha256': hashlib.sha256(data).hexdigest()}

        with tempfile.TemporaryDirectory() as tmp, contextlib.redirect_stdout(io.StringIO()):
            out = Path(tmp) / 'capture'
            COLLECT['capture'](Recovery(), out)
            report = json.loads((out / 'manifest.json').read_text())
            self.assertEqual(report['slot'], '_a')
            self.assertEqual(len(report['files']), 9)
            self.assertEqual((out.stat().st_mode & 0o777), 0o700)
            self.assertIn('vendor/etc/fstab.mt6789', report['files'])
            self.assertEqual(len(list(out.glob('*_a.img'))), 8)
