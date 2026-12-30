# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the TEST2 PC workflow locally without invoking a real adb."""
import contextlib
import hashlib
import io
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

DLKM = Path(__file__).resolve().parent / 'dlkm'
with patch.object(sys, 'path', [str(DLKM)] + sys.path):
    package = runpy.run_path(str(DLKM / 'package.py'))

UJI = package['UJI']
REMOTE = '/tmp/x6833b-adb.AB12cd34'
CHECKS = ('INDEX-PASS 158 modprobe -D\n'
          'PAYLOAD-PASS 162 SHA256, private mount removed\n')


class PackageTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.result = self.root / 'report.txt'
        self.files = UJI['SEND'] + ('uji.py', 'ready.sh')
        sums = []
        for name in self.files:
            data = name.encode('ascii')
            (self.root / name).write_bytes(data)
            sums.append(hashlib.sha256(data).hexdigest() + '  ' + name + '\n')
        (self.root / 'SHA256SUMS').write_text(''.join(sums))

    def attempt(self, modules=False, ready='status=TEST9_SIAP', extra='', transfer_error=False):
        self.commands = []
        self.scripts = []

        def adb(argv, **kwargs):
            self.commands.append(argv[1:])
            self.assertEqual(argv[0], 'fixture-adb')
            if argv[1] == 'push' and transfer_error:
                raise subprocess.CalledProcessError(1, argv)
            output = ''
            if 'input' in kwargs:
                self.scripts.append(kwargs['input'])
                if kwargs['input'] == b'ready.sh':
                    output = ready + '\n'
                else:
                    output = CHECKS + extra
                    if modules:
                        output += 'MODULES-PASS 5 loaded and removed\nstatus=DLKM_TEST2_MODUL_OK\n'
                    else:
                        output += 'status=DLKM_TEST2_FS_OK\n'
            return subprocess.CompletedProcess(argv, 0, output.encode())

        with patch.dict(UJI['run'].__globals__, HERE=self.root), \
                patch.object(subprocess, 'run', adb), \
                patch.object(subprocess, 'check_output', return_value=REMOTE.encode()), \
                contextlib.redirect_stdout(io.StringIO()):
            UJI['run']('fixture-adb', self.result, modules)

    def test_default_does_not_request_loading(self):
        self.attempt()
        self.assertEqual(self.scripts, [b'ready.sh', f'exec sh {REMOTE}/uji.sh 2>&1\n'.encode()])
        self.assertEqual([a[-1] for a in self.commands if a[0] == 'push'],
                         [REMOTE + '/' + n for n in UJI['SEND']])
        self.assertEqual(self.commands[-1], ['shell', '-T', 'rmdir', REMOTE])
        self.assertIn('status=DLKM_TEST2_FS_OK', self.result.read_text())
        with self.assertRaises(FileExistsError):
            self.attempt()
        self.assertFalse(self.commands)

    def test_archive_checked_before_decompression(self):
        self.assertIn('modul.ram.gz', UJI['SEND'])
        self.assertNotIn('vendor_dlkm.test', UJI['SEND'])
        script = (DLKM / 'device/uji.sh').read_text()
        order = [script.index(token) for token in ['cd "$work"', 'stop hash_archive',
                 'gzip -dc < modul.ram.gz > vendor_dlkm.test', 'stop hash_image', 'chmod 700 probe']]
        self.assertEqual(sorted(order), order)

    def test_module_load_is_explicit(self):
        self.attempt(True)
        self.assertEqual(self.scripts[-1], f'exec sh {REMOTE}/uji.sh --modul 2>&1\n'.encode())
        self.assertIn('status=DLKM_TEST2_MODUL_OK', self.result.read_text())

    def test_changed_file_rejected_before_contact(self):
        (self.root / 'probe').write_bytes(b'changed')
        with self.assertRaisesRegex(ValueError, 'probe'):
            self.attempt()
        self.assertFalse(self.commands)

    def test_changed_slot_never_transfers_payload(self):
        with self.assertRaises(ValueError):
            self.attempt(True, ready='STOP=slot')
        self.assertEqual(self.commands, [['shell', '-T', 'sh', '-s']])
        self.assertEqual(self.result.read_text(), 'STOP=slot\n')

    def test_cleanup_on_failed_push(self):
        with self.assertRaises(subprocess.CalledProcessError):
            self.attempt(True, transfer_error=True)
        self.assertEqual(self.commands[-2], ['shell', '-T', 'rm', '-f'] +
                         [REMOTE + '/' + n for n in UJI['SEND']])
        self.assertEqual(self.commands[-1], ['shell', '-T', 'rmdir', REMOTE])
        self.assertEqual(self.scripts, [b'ready.sh'])

    def test_stop_takes_precedence_over_success_line(self):
        with self.assertRaises(ValueError):
            self.attempt(True, extra='STOP=unload:mii\n')
        self.assertEqual(self.commands[-1], ['shell', '-T', 'rmdir', REMOTE])

    def test_android_dependency_order(self):
        base = '/vendor_dlkm/lib/modules/'
        for name in ('a.ko', 'b.ko', 'c.ko'):
            (self.root / name).touch()
        (self.root / 'modules.dep').write_text(
            f'{base}a.ko: {base}b.ko {base}c.ko\n{base}b.ko:\n{base}c.ko:\n')
        (self.root / 'modules.softdep').write_text('softdep a pre: c\nsoftdep a pre: b\n')
        out = package['expected_dependencies'](self.root).decode()
        self.assertIn(f'pre-dependencies:\nc\nb\nHard dependencies:\n{base}c.ko\n{base}b.ko\n{base}a.ko\n', out)
        (self.root / 'd.ko').touch()
        with self.assertRaisesRegex(ValueError, 'inventory'):
            package['expected_dependencies'](self.root)

    def test_mksh_builtin_alias_is_not_used_for_hashes(self):
        for path in ('check/cek.sh', 'device/ready.sh', 'device/uji.sh'):
            self.assertNotRegex((DLKM / path).read_text(), r'\$\(hash\s|(?m:^hash\(\))')
