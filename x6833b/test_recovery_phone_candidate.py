# SPDX-License-Identifier: GPL-2.0-only
import gzip
from pathlib import Path
import runpy
import struct
import unittest
from unittest.mock import patch


PHONE = runpy.run_path(str(Path(__file__).parent / 'recovery/e3/phone_candidate.py'))
FIXTURE = runpy.run_path(str(Path(__file__).parent / 'test_recovery_mount_candidate.py'))
common = PHONE['common']


class NewModuleCandidateTest(unittest.TestCase):
    def setUp(self):
        self.files = FIXTURE['MountCandidateTest']().baseline()
        self.files['fox-stage'] = b'set -o pipefail\n' + self.files['fox-stage']
        self.original = FIXTURE['archive'](self.files)
        self.modules = {'lib/modules/a.ko': b'NEW module bytes',
                        'lib/modules/new-provider.ko': b'NEW provider',
                        'lib/modules/optional.ko': b'NEW optional',
                        'lib/modules/modules.load': b'a.ko\nnew-provider.ko\n'}
        self.helpers = {'fox-menu': b'new menu', 'fox-mountns': b'new helper'}
        self.report = {'release': '6.12.test-x6833b-bsp',
                       'automatic': ['a.ko', 'new-provider.ko'], 'optional': ['optional.ko']}

    def assemble(self):
        result, count = PHONE['assemble'](self.original, self.modules, self.helpers, self.report)
        return {n: (f, d, raw) for n, f, d, raw in common.records(result)}, count

    def test_shared_names_use_new_bytes_and_all_new_providers_are_included(self):
        files, _ = self.assemble()
        self.assertEqual({n: d for n, (f, d, raw) in files.items() if n.endswith('.ko')},
                         {n: d for n, d in self.modules.items() if n.endswith('.ko')})
        self.assertNotEqual(files['lib/modules/a.ko'][1], self.files['lib/modules/a.ko'])

    def test_obsolete_modules_are_removed_not_used_as_a_fallback(self):
        self.files['lib/modules/obsolete.ko'] = b'OLD'
        self.original = FIXTURE['archive'](self.files)
        files, _ = self.assemble()
        self.assertNotIn('lib/modules/obsolete.ko', files)

    def test_optional_modules_are_present_but_not_automatic(self):
        files, _ = self.assemble()
        self.assertEqual(files['e3-automatic.load'][1], b'a.ko\nnew-provider.ko\n')
        self.assertEqual(files['e3-optional.load'][1], b'optional.ko\n')
        self.assertNotIn(b'optional.ko', files['lib/modules/modules.load'][1])
        self.assertIn('lib/modules/optional.ko', files)

    def test_original_oem_files_policy_and_rom_checks_remain_byte_identical(self):
        files, _ = self.assemble()
        before = {n: raw for n, f, d, raw in common.records(self.original)}
        for name in ('vendor/bin/oem', 'sepolicy', 'fstab', 'fox-system', 'fox-vendor'):
            self.assertEqual(files[name][2], before[name])
        stage = files['fox-stage'][1]
        for marker in (b'original ROM and OEM checks', b'/fox-view || stop_at view',
                       b'original final checks and atomic publication'):
            self.assertIn(marker, stage)
        self.assertIn(b'|| stop_at kernel', stage)
        self.assertIn(b'|| stop_at modules', stage)
        self.assertIn(b'/fox-mountns publish', stage)

    def test_purpose_and_kernel_hash_manifest_describe_new_modules_not_the_old_set(self):
        files, _ = self.assemble()
        self.assertIn(b'NEW paired v3b', files['e3-mount-purpose'][1])
        self.assertNotIn('e3-fixture-purpose', files)
        self.assertEqual(files['e3-kernel.release'][1], b'6.12.test-x6833b-bsp\n')
        for name, data in self.modules.items():
            self.assertIn((PHONE['digest'](data) + '  /' + name + '\n').encode(),
                          files['e3-stage.sha256'][1])
        self.assertIn(b'mtk_chg_det\n', files['e3-forbidden.load'][1])
        self.assertIn(b'OrangeFox E3-NewModules', files['cek'][1])
        self.assertIn(b'|kernel|modules|', files['cek'][1])

    def test_module_paths_cannot_replace_an_oem_or_policy_file(self):
        self.modules['lib/modules/../../sepolicy'] = b'bad'
        with self.assertRaisesRegex(ValueError, 'outside flat'):
            self.assemble()

    def test_existing_entry_metadata_is_preserved(self):
        files, _ = self.assemble()
        before = {n: f for n, f, d, raw in common.records(self.original)}
        for name in set(before) & set(files):
            self.assertEqual(before[name][:6], files[name][0][:6])
            self.assertEqual(before[name][7:], files[name][0][7:])


class BootPairLayoutTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        header = bytearray(4096)
        header[:8] = b'ANDROID!'
        struct.pack_into('<4I', header, 8, 3, 4, 570425772, 1584)
        struct.pack_into('<I', header, 40, 4)
        header[44:49] = b'test\0'
        cls.original = bytes(header) + common.pad(b'old', 4096) + common.pad(b'init', 4096)
        cls.original += bytes(67108864 - len(cls.original) - 64)
        cls.original += struct.pack('>4sIIQQQ28x', b'AVBf', 1, 0, 12288, 12288, 1344)

    def test_v4_roundtrip_preserves_header_os_version_cmdline_and_init_ramdisk(self):
        image = bytes(56) + b'ARM\x64' + bytes(4096)
        kernel = gzip.compress(image, mtime=0)
        result = PHONE['boot_payload'](self.original, kernel)
        header, _, ramdisk = PHONE['split_boot'](self.original)
        self.assertEqual(result[:8], header[:8])
        self.assertEqual(result[12:4096], header[12:4096])
        self.assertEqual(struct.unpack_from('<I', result, 8)[0], len(kernel))
        self.assertEqual(result[4096:4096+len(kernel)], kernel)
        offset = 4096 + ((len(kernel)+4095)//4096)*4096
        self.assertEqual(result[offset:offset+len(ramdisk)], b'init')

    def test_rejects_non_gzip_or_non_arm64_kernel(self):
        for kernel in (b'bad', gzip.compress(b'bad')):
            with self.assertRaises(ValueError):
                PHONE['boot_payload'](self.original, kernel)

    def test_refuses_an_unexpected_boot_header_or_signature_layout(self):
        for offset, value in ((40, 3), (1580, 4096), (20, 1)):
            image = bytearray(self.original)
            struct.pack_into('<I', image, offset, value)
            with self.assertRaisesRegex(ValueError, 'v4 layout'):
                PHONE['split_boot'](bytes(image))

    def test_signed_boot_keeps_rsa_algorithm_and_original_rollback_without_disable_flags(self):
        calls = []
        def run(command, **kwargs):
            calls.append(command)
        with patch.dict(PHONE['add_footer'].__globals__, subprocess=type('Commands', (), {'run': staticmethod(run)})):
            PHONE['add_footer'](Path('boot.img'), 'boot', 67108864, ['avbtool'], Path('private-key.pem'))
        command = calls[0]
        self.assertEqual(command[command.index('--algorithm')+1], 'SHA256_RSA2048')
        self.assertEqual(command[command.index('--rollback_index')+1], '1')
        self.assertNotIn('--flags', command)
        self.assertEqual(calls[1][1], 'verify_image')
