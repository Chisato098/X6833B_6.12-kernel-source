# SPDX-License-Identifier: GPL-2.0-only
"""Reject modified or unrelated files before creating an offline filesystem."""
import hashlib
import json
from pathlib import Path
import runpy
import tempfile
import unittest


DLKM = runpy.run_path(str(Path(__file__).with_name('make-dlkm.py')))


class DlkmImageTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.prefix = self.root / DLKM['PREFIX']
        self.prefix.mkdir(parents=True)
        for name in DLKM['METADATA'] | {'test.ko'}:
            (self.prefix / name).write_text('test.ko\n' if name == 'modules.load' else 'fixture\n')
        self.report = {'vendor_dlkm': ['test.ko'], 'insmod': [], 'optional': [],
                       'sha256': {str(f.relative_to(self.root)): hashlib.sha256(f.read_bytes()).hexdigest()
                                  for f in self.prefix.iterdir()}}
        self.write_manifest()

    def write_manifest(self):
        (self.root / 'stages.json').write_text(json.dumps(self.report))

    def test_manifest_and_source(self):
        files = DLKM['validate_source'](self.root)
        self.assertEqual(set(files), DLKM['METADATA'] | {'test.ko'})

    def test_tampered_file(self):
        (self.prefix / 'test.ko').write_text('modified\n')
        with self.assertRaisesRegex(ValueError, 'file missing or changed'):
            DLKM['validate_source'](self.root)

    def test_resident_provider_is_identical_and_never_automatic(self):
        self.report.update(resident=['early.ko'], vendor_boot=['early.ko'],
                           stock={'old.ko': {'stage': 'vendor_boot', 'provider': 'early.ko'}})
        early = self.root / 'vendor_boot/lib/modules/early.ko'
        early.parent.mkdir(parents=True)
        for path in (early, self.prefix / 'early.ko'):
            path.write_bytes(b'early')
            self.report['sha256'][str(path.relative_to(self.root))] = DLKM['digest'](path)
        self.write_manifest()
        self.assertIn('early.ko', DLKM['validate_source'](self.root))
        early.write_bytes(b'different')
        with self.assertRaisesRegex(ValueError, 'differs from first stage'):
            DLKM['validate_source'](self.root)
        self.report['vendor_dlkm'].append('early.ko')
        self.write_manifest()
        with self.assertRaisesRegex(ValueError, 'invalid module inventory'):
            DLKM['validate_source'](self.root)

    def test_never_follow_file_symlinks(self):
        target = self.root / 'host-file'
        original = self.prefix / 'test.ko'
        original.rename(target)
        original.symlink_to(target)
        with self.assertRaisesRegex(ValueError, 'file missing or changed'):
            DLKM['validate_source'](self.root)

    def test_unrelated_files_or_firmware(self):
        (self.prefix / 'private.bin').write_text('not a module')
        with self.assertRaisesRegex(ValueError, 'unexpected directory'):
            DLKM['validate_source'](self.root)

    def test_reject_duplicate_module_and_traversal(self):
        for names in [['test.ko', 'test.ko'], ['../test.ko'], ['nested/test.ko'], []]:
            with self.subTest(names=names):
                self.report['vendor_dlkm'] = names
                self.write_manifest()
                with self.assertRaisesRegex(ValueError, 'invalid module inventory'):
                    DLKM['validate_source'](self.root)

    def test_reject_changed_load_order_even_with_updated_hash(self):
        f = self.prefix / 'modules.load'
        f.write_text('other.ko\n')
        self.report['sha256'][str(f.relative_to(self.root))] = hashlib.sha256(f.read_bytes()).hexdigest()
        self.write_manifest()
        with self.assertRaisesRegex(ValueError, 'automatic load order differs'):
            DLKM['validate_source'](self.root)

    def test_geometry_is_4k_aligned_with_test_overhead(self):
        for sizes in [[], [0], [1, 4096, 4097], [40 << 20, 55]]:
            with self.subTest(sizes=sizes):
                size = DLKM['image_size'](sizes)
                self.assertEqual(size % (1 << 20), 0)
                self.assertGreaterEqual(size, sum(sizes) + (2 << 20))

    def test_explicit_data_area_budget_rejects_overflow(self):
        size = DLKM['image_size']([10 << 20])
        self.assertEqual(DLKM['image_size']([10 << 20], size), size)
        with self.assertRaisesRegex(ValueError, 'exceeds the supplied'):
            DLKM['image_size']([10 << 20], size - 4096)
        for bad in [0, -4096, 4095, 10.5]:
            with self.subTest(bad=bad), self.assertRaisesRegex(ValueError, 'positive 4096-byte'):
                DLKM['image_size']([1], bad)
