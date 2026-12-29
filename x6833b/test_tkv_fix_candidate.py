# SPDX-License-Identifier: GPL-2.0-only
import hashlib
from pathlib import Path
import runpy
import unittest


FIX = runpy.run_path(str(Path(__file__).parent/'recovery/e3/tkv_fix_candidate.py'))
CPIO = runpy.run_path(str(Path(__file__).parent/'test_recovery_mount_candidate.py'))


class TkvRepairCandidateTest(unittest.TestCase):
    def setUp(self):
        self.files = {'lib/modules/tkv.ko': b'original 6.12 TKV',
                      'lib/modules/a.ko': b'other original 6.12 module',
                      'lib/modules/modules.load': b'a.ko\ntkv.ko\n',
                      'sepolicy': b'original policy', 'fox-stage': b'original OEM/ROM checks',
                      'e3-mount-purpose': (FIX['PHONE']['PURPOSE']+'\n').encode()}
        self.files['e3-stage.sha256'] = ''.join(
            hashlib.sha256(data).hexdigest()+'  /'+name+'\n'
            for name, data in sorted(self.files.items()) if name.startswith('lib/modules/')).encode()

    def rewrite(self, module=b'corrected 6.12 TKV'):
        return FIX['rewrite'](CPIO['archive'](self.files), module)

    def test_only_one_module_purpose_and_its_manifest_change(self):
        before = {name: (f, data, raw) for name, f, data, raw in FIX['common'].records(CPIO['archive'](self.files))}
        after = {name: (f, data, raw) for name, f, data, raw in FIX['common'].records(self.rewrite())}
        self.assertEqual(set(before), set(after))
        self.assertEqual({name for name in before if before[name] != after[name]}, FIX['REPLACED'])
        self.assertEqual(after['lib/modules/a.ko'][2], before['lib/modules/a.ko'][2])
        self.assertEqual(after['sepolicy'][2], before['sepolicy'][2])
        self.assertEqual(after['fox-stage'][2], before['fox-stage'][2])
        self.assertIn(hashlib.sha256(b'corrected 6.12 TKV').hexdigest().encode(), after['e3-stage.sha256'][1])

    def test_stale_original_hashes_are_rejected(self):
        self.files['lib/modules/a.ko'] += b'changed'
        with self.assertRaisesRegex(ValueError, 'original stage hash mismatch'):
            self.rewrite()

    def test_unchanged_tkv_cannot_be_claimed_as_a_repair(self):
        with self.assertRaisesRegex(ValueError, 'did not change'):
            self.rewrite(self.files['lib/modules/tkv.ko'])

    def test_missing_or_duplicate_manifest_entries_are_rejected(self):
        manifest = self.files['e3-stage.sha256']
        for changed in (b'', manifest+manifest.splitlines(keepends=True)[0]):
            self.files['e3-stage.sha256'] = changed
            with self.assertRaises(ValueError):
                self.rewrite()

    def test_refuses_an_already_repaired_or_unrelated_image(self):
        self.files['e3-mount-purpose'] = (FIX['PURPOSE']+'\n').encode()
        with self.assertRaisesRegex(ValueError, 'original E3 purpose'):
            self.rewrite()
