# SPDX-License-Identifier: GPL-2.0-only
from pathlib import Path
from contextlib import ExitStack
import gzip
import json
import runpy
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch


COMBINED = runpy.run_path(str(Path(__file__).parent / 'recovery/e3/combined.py'))
CHECK = runpy.run_path(str(Path(__file__).parent / 'recovery/e3/check_log.py'))
entry, records = COMBINED['entry'], COMBINED['records']


def archive(files):
    result = bytearray()
    for inode, (name, data) in enumerate(files.items(), 1):
        result.extend(entry(name, [inode, 0o100644, 0, 0, 1] + [0] * 8, data))
    result.extend(entry('TRAILER!!!', [len(files) + 1, 0, 0, 0, 1] + [0] * 8, b''))
    return COMBINED['pad'](bytes(result), 512)


class CombinedRecoveryTest(unittest.TestCase):
    def baseline(self):
        return {
            'init.recovery.service.rc': b'service recovery /system/bin/recovery\n    disabled\n',
            'fox-menu': b'old-menu', 'fox-stage': b'original ROM/storage checks',
            'vendor/bin/oem': b'original OEM binary',
            'sepolicy': b'original policy', 'fstab': b'original fstab',
            'lib/modules/old.ko': b'old', 'lib/modules/shared.ko': b'old-shared',
            'lib/modules/modules.load': b'old.ko\nshared.ko\n',
        }

    def combine(self, files=None):
        base = archive(files if files is not None else self.baseline())
        modules = {'lib/modules/new.ko': b'new', 'lib/modules/shared.ko': b'new-shared',
                   'lib/modules/opt.ko': b'optional', 'lib/modules/modules.load': b'new.ko\nshared.ko\n'}
        result, unchanged = COMBINED['assemble'](
            base, modules, {'fox-menu': b'new-menu', 'fox-mountns': b'namespace-helper'},
            ['new.ko', 'shared.ko'], ['opt.ko'], 'test-release')
        return list(records(base)), list(records(result)), unchanged

    def test_oem_policy_storage_and_original_metadata_are_byte_identical(self):
        before, after, unchanged = self.combine()
        originals = {n: raw for n, f, d, raw in before}
        current = {n: raw for n, f, d, raw in after}
        for name in ('fox-stage', 'vendor/bin/oem', 'sepolicy', 'fstab'):
            self.assertEqual(originals[name], current[name])
        self.assertEqual(unchanged, 4)

    def test_old_modules_are_removed_and_shared_names_are_replaced(self):
        _, after, _ = self.combine()
        current = {n: d for n, f, d, raw in after}
        self.assertNotIn('lib/modules/old.ko', current)
        self.assertEqual(current['lib/modules/shared.ko'], b'new-shared')
        self.assertEqual(current['lib/modules/new.ko'], b'new')

    def test_optional_is_not_promoted_into_automatic_list(self):
        _, after, _ = self.combine()
        current = {n: d for n, f, d, raw in after}
        self.assertEqual(current['e3-automatic.load'], b'new.ko\nshared.ko\n')
        self.assertEqual(current['e3-optional.load'], b'opt.ko\n')
        self.assertEqual(current['lib/modules/modules.load'], current['e3-automatic.load'])

    def test_only_the_recovery_command_is_changed_in_service(self):
        _, after, _ = self.combine()
        current = {n: d for n, f, d, raw in after}
        self.assertEqual(current['init.recovery.service.rc'],
                         b'service recovery /fox-mountns recovery\n    disabled\n')

    def test_new_helper_is_executable_and_manifest_covers_optional(self):
        _, after, _ = self.combine()
        current = {n: (f, d) for n, f, d, raw in after}
        self.assertEqual(current['fox-mountns'][0][1], 0o100700)
        self.assertIn(b'  /lib/modules/opt.ko\n', current['e3-stage.sha256'][1])
        self.assertIn(b'NOT a phone image', current['e3-fixture-purpose'][1])
        self.assertIn(b'mtk_chg_det\n', current['e3-forbidden.load'][1])

    def test_refuses_a_module_outside_the_expected_directory(self):
        files = dict(self.baseline(), **{'vendor/modules/unsafe.ko': b'unknown'})
        with self.assertRaisesRegex(ValueError, 'unexpected module directory'):
            self.combine(files)

    def test_refuses_an_unexpected_recovery_service(self):
        files = self.baseline()
        files['init.recovery.service.rc'] = b'service recovery /other-wrapper\n'
        with self.assertRaisesRegex(ValueError, 'unexpected baseline recovery service'):
            self.combine(files)

    def test_cannot_use_replacement_paths_to_change_oem_files(self):
        with self.assertRaisesRegex(ValueError, 'outside the fixture allowlist'):
            COMBINED['assemble'](archive(self.baseline()), {'lib/modules/../../sepolicy': b'bad'},
                                 {'fox-menu': b'menu', 'fox-mountns': b'helper'}, [], [], 'test')


class CombinedStageValidationTest(unittest.TestCase):
    release = '6.12.test-x6833b-bsp'

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.data = {
            'lib/modules/a.ko': b'a', 'lib/modules/b.ko': b'b',
            'lib/modules/modules.load': b'a.ko\n',
            'lib/modules/modules.load.recovery': b'a.ko\n',
            'kernel/kernel.release': (self.release + '\n').encode(),
            'kernel/Image.gz': gzip.compress(bytes(56) + b'ARM\x64' +
                                             f'Linux version {self.release} test'.encode()),
            'kernel/module-cert.x509': b'certificate',
            'kernel/vmlinux.symvers': b'kernel versions',
        }
        for name, data in self.data.items():
            p = self.root / name
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_bytes(data)
        self.report = {'automatic': ['a.ko'], 'optional': ['b.ko'], 'module_files': 2,
                       'symbol_versions': 12, 'release': self.release}
        self.write_report()

    def write_report(self):
        self.report['sha256'] = {n: COMBINED['digest']((self.root / n).read_bytes()) for n in self.data}
        (self.root / 'recovery.json').write_text(json.dumps(self.report))

    def load(self, **overrides):
        def read_module(path):
            return SimpleNamespace(path=path, release=self.release)
        replacements = dict(REPORT=dict(COMBINED['REPORT'], read_module=read_module),
                            read_symvers=lambda path: {}, check_versions=lambda mods, versions: (12, []),
                            verify_signatures=lambda modules, cert: None)
        replacements.update(overrides)
        with ExitStack() as stack:
            stack.enter_context(patch.dict(COMBINED['load_stage'].__globals__, replacements))
            return COMBINED['load_stage'](self.root)

    def test_valid_lists_pair_and_module_bytes_are_returned(self):
        report, files, image = self.load()
        self.assertEqual((len(report['automatic']), len(report['optional'])), (1, 1))
        self.assertEqual(files['lib/modules/b.ko'], b'b')
        self.assertEqual(image[56:60], b'ARM\x64')

    def test_refuses_tampered_stage_bytes(self):
        (self.root / 'lib/modules/b.ko').write_bytes(b'tampered')
        with self.assertRaisesRegex(ValueError, 'hash mismatch'):
            self.load()

    def test_refuses_an_unlisted_stage_file(self):
        (self.root / 'lib/modules/extra.ko').write_bytes(b'extra')
        with self.assertRaisesRegex(ValueError, 'manifest differs'):
            self.load()

    def test_refuses_symlinked_modules(self):
        (self.root / 'lib/modules/b.ko').unlink()
        (self.root / 'lib/modules/b.ko').symlink_to('a.ko')
        with self.assertRaisesRegex(ValueError, 'regular files'):
            self.load()

    def test_refuses_optional_automatic_overlap(self):
        self.report['optional'] = ['a.ko']
        self.write_report()
        with self.assertRaisesRegex(ValueError, 'duplicate module lists'):
            self.load()

    def test_refuses_a_held_module_even_with_updated_hashes(self):
        self.report['automatic'] = ['mtk_chg_det.ko']
        old = 'lib/modules/a.ko'
        (self.root / old).rename(self.root / 'lib/modules/mtk_chg_det.ko')
        self.data['lib/modules/mtk_chg_det.ko'] = self.data.pop(old)
        self.write_report()
        with self.assertRaisesRegex(ValueError, 'held module'):
            self.load()

    def test_refuses_optional_promotion_in_load_metadata(self):
        (self.root / 'lib/modules/modules.load').write_bytes(b'a.ko\nb.ko\n')
        self.write_report()
        with self.assertRaisesRegex(ValueError, 'automatic load metadata'):
            self.load()

    def test_refuses_a_real_crc_mismatch(self):
        with self.assertRaisesRegex(ValueError, 'ABI failure'):
            self.load(check_versions=lambda mods, versions: (11, ['a: wrong CRC']))

    def test_refuses_a_different_kernel_image(self):
        (self.root / 'kernel/Image.gz').write_bytes(gzip.compress(b'wrong kernel'))
        self.write_report()
        with self.assertRaisesRegex(ValueError, 'kernel image/release mismatch'):
            self.load()


class CombinedLogTest(unittest.TestCase):
    fixture = {'automatic': 182, 'optional': 6}

    def output(self):
        lines = [
            'BOOT-TEST E3 combined preflight automatic=182 optional=0 heaps=4 zram=lz4',
            'BOOT-TEST E3 private recovery namespace', 'BOOT-TEST E3 menu done',
        ]
        for name in sorted(CHECK['VOLUMES']['stock']):
            lines.extend([f'BOOT-TEST E3 mount /{name} value=RAM_{name}',
                          f'MINFO 50 37 259:1 / /{name} ro,nosuid,nodev,noexec,noatime - ext4 /dev/test ro,norecovery',
                          f'BOOT-TEST E3 volume /{name} errors=0'])
        lines.extend(['BOOT-TEST E3 result=0',
                      'BOOT-TEST E3 combined automatic=182 optional=6 loaded=189',
                      'BOOT-TEST E3 combined result=0', 'X6833B-QEMU done'])
        return '\n'.join(lines) + '\n'

    def test_requires_real_phase_counts_and_exact_volumes(self):
        result = CHECK['verify'](self.output(), self.fixture, 'stock')
        self.assertEqual(len(result['volumes']), 6)
        self.assertFalse(result['physical_validation'])
        self.assertFalse(result['oem_authentication_tested'])

    def test_rejects_zero_volume_success(self):
        output = '\n'.join(n for n in self.output().splitlines() if ' volume ' not in n)
        with self.assertRaisesRegex(ValueError, 'tested volumes'):
            CHECK['verify'](output, self.fixture, 'stock')

    def test_rejects_duplicate_success_markers(self):
        with self.assertRaisesRegex(ValueError, 'duplicated'):
            CHECK['verify'](self.output() + 'BOOT-TEST E3 result=0\n', self.fixture, 'stock')

    def test_rejects_optional_autoload(self):
        output = self.output().replace('optional=0 heaps=4', 'optional=6 heaps=4')
        with self.assertRaisesRegex(ValueError, 'inconsistent'):
            CHECK['verify'](output, self.fixture, 'stock')

    def test_rejects_a_success_from_the_wrong_partition_layout(self):
        with self.assertRaisesRegex(ValueError, 'tested volumes'):
            CHECK['verify'](self.output(), self.fixture, 'absent')

    def test_rejects_wrong_sentinel_contents(self):
        output = self.output().replace('value=RAM_vendor\n', 'value=RAM_wrong\n')
        with self.assertRaisesRegex(ValueError, 'sentinel'):
            CHECK['verify'](output, self.fixture, 'stock')

    def test_rejects_kernel_warnings_and_hidden_failure_lines(self):
        for text in ('WARNING: CPU: 0', 'BOOT-TEST E3 combined FAIL optional-load',
                     'Unknown symbol test_symbol', 'BOOT-TEST E3 FAIL unmount-command',
                     'BUG: unable to handle page fault', '[   2.5][ T1] kernel BUG: bad state',
                     'Oops: 00000000', 'Kernel panic - not syncing: init died',
                     'driver: disagrees about version of symbol module_layout'):
            with self.subTest(text=text), self.assertRaisesRegex(ValueError, 'failure'):
                CHECK['verify'](self.output() + text, self.fixture, 'stock')

    def test_userspace_debug_log_is_not_a_kernel_bug(self):
        output = self.output() + 'TAIL I:DEBUG: OrangeFox: the startup script has been executed.\n'
        self.assertEqual(CHECK['verify'](output, self.fixture, 'stock')['result'], 0)
        self.assertFalse(CHECK['has_kernel_failure']('I:DEBUG: ordinary diagnostic'))
        self.assertTrue(CHECK['has_kernel_failure']('I:DEBUG: BUG: actual fault'))

    def test_requires_kernel_mountinfo_not_only_success_messages(self):
        output = '\n'.join(n for n in self.output().splitlines() if not n.startswith('MINFO '))
        with self.assertRaisesRegex(ValueError, 'mountinfo'):
            CHECK['verify'](output, self.fixture, 'stock')

    def test_refuses_writable_mountinfo(self):
        output = self.output().replace(' ro,nosuid,', ' rw,nosuid,')
        with self.assertRaisesRegex(ValueError, 'mountinfo'):
            CHECK['verify'](output, self.fixture, 'stock')

    def test_refuses_ext4_journal_replay(self):
        output = self.output().replace('ro,norecovery', 'ro')
        with self.assertRaisesRegex(ValueError, 'mountinfo'):
            CHECK['verify'](output, self.fixture, 'stock')

    def test_rejects_nonzero_results_even_beside_success_messages(self):
        with self.assertRaisesRegex(ValueError, 'nonzero'):
            CHECK['verify'](self.output() + 'BOOT-TEST E3 result=1\n', self.fixture, 'stock')

    def test_requires_automatic_then_mount_then_optional_phase_order(self):
        lines = self.output().splitlines()
        lines[0], lines[-3] = lines[-3], lines[0]
        with self.assertRaisesRegex(ValueError, 'out of order'):
            CHECK['verify']('\n'.join(lines), self.fixture, 'stock')
