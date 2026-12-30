# SPDX-License-Identifier: GPL-2.0-only
"""Keep the display experiment isolated from TEST9 and verify its test matrix."""
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

DLKM = Path(__file__).resolve().parent / 'dlkm'
with patch.object(sys, 'path', [str(DLKM)] + sys.path):
    import drm_guest
    import drm_lab
    import pair


class DrmTest(unittest.TestCase):
    def test_three_separate_builds(self):
        with tempfile.TemporaryDirectory() as name:
            root = Path(name)
            base, providers, mods = drm_lab.prepare(DLKM.parent.parent, root, 'base')
            target, other, board_mods = drm_lab.prepare(DLKM.parent.parent, root, 'target')
            guest, no_providers, peer = drm_lab.prepare(DLKM.parent.parent, root, 'guest')
            self.assertEqual(len(providers), 26)
            self.assertEqual(providers, other)
            self.assertEqual(mods, board_mods)
            self.assertEqual(mods, {'mediatek-drm'})
            self.assertEqual(peer, {'x6833b_drm_test'})
            self.assertEqual(no_providers, [])
            self.assertEqual(sum(n.endswith('.c') for n in base), 81)
            self.assertEqual(target.keys() - base.keys(), {'x6833b_drm.c', 'x6833b_drm.h'})
            self.assertEqual(guest.keys() - target.keys(), {'drm_peer.c'})
            for key in target.keys() & guest.keys():
                self.assertEqual(target[key], guest[key])
            self.assertTrue(all(p.is_file() for p in (target | guest).values()))

    def test_no_drm_lab_build_can_extend_test9(self):
        with tempfile.TemporaryDirectory() as name:
            root = Path(name)
            (root / 'pair.json').write_text('{}')
            for report in [{'drm': v} for v in ('base', 'target', 'guest')] + [
                    {'modules': {'x6833b_drm_test.ko': 'changed'}}]:
                (root / 'build.json').write_text(json.dumps(report))
                with self.subTest(report=report), self.assertRaisesRegex(ValueError, 'DRM lab builds'):
                    pair.extend(root, root, root / 'out')
                self.assertFalse((root / 'out').exists())

    def test_virtual_runtime_requires_both_clients_and_cleanup(self):
        btf = 'a' * 64
        good = btf + '  /sys/kernel/btf/x6833b_drm_test\n'
        for bits, layer, panel in [(32, 136, 20), (64, 168, 32)]:
            for case in ('permissions', f'layers={layer}', f'panels={panel}', 'prefix-and-dispatch'):
                good += f'DRM_PASS:bits={bits} {case}\n'
        good += 'DRM_UNLOADED\n'
        drm_guest.validate(good, btf)
        for bad in (good * 2, good.replace('DRM_UNLOADED', ''), good.replace('bits=32', 'bits=64'),
                    good.replace('layers=136', 'layers=168'), good.replace(btf, 'b' * 64),
                    good + 'Unknown symbol', good + 'DRM_FAIL:line=19', good + 'X6833B-LAB-FAIL'):
            with self.assertRaises(ValueError):
                drm_guest.validate(bad, btf)
