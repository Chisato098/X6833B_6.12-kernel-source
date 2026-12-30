# SPDX-License-Identifier: GPL-2.0-only
import runpy
import unittest
from pathlib import Path


VERIFY = runpy.run_path(str(Path(__file__).with_name('verify-candidates.py')))
MAGIC = '6.12.121-x6833b-bsp SMP preempt mod_unload modversions aarch64'


def modules(*names):
    module = VERIFY['REPORT']['Module']
    return {VERIFY['normalize'](n): [module(Path(n + '.ko'), MAGIC, ())] for n in names}


class CandidateTest(unittest.TestCase):
    def test_gpueb_requires_concrete_provider(self):
        for available, expected in [((), 'unresolved'), (('mtk_gpueb',), 'mtk_gpueb.ko')]:
            rows, roots = VERIFY['select'](['gpueb.ko'], modules(*available), MAGIC, set())
            self.assertEqual(rows, {'gpueb.ko': expected})
            self.assertEqual(roots, list(available))

    def test_select_soc_providers_before_filename_matches(self):
        for old, chosen in VERIFY['REPLACEMENTS'].items():
            with self.subTest(old=old):
                rows, roots = VERIFY['select']([old + '.ko'], modules(old, chosen), MAGIC, set())
                self.assertEqual(rows, {old + '.ko': chosen + '.ko'})
                self.assertEqual(roots, [VERIFY['normalize'](chosen)])
                with self.assertRaisesRegex(ValueError, 'missing MT6789 replacement'):
                    VERIFY['select']([old + '.ko'], modules(old), MAGIC, set())

    def test_tag_missing_and_builtin_without_loading_them(self):
        rows, roots = VERIFY['select'](['lzo.ko', 'unknown.ko', 'tran_rhi.ko'],
                                       modules('tran_rhi'), MAGIC, {'lzo.ko'})
        self.assertEqual(roots, ['tran_rhi'])
        self.assertEqual(rows, {'lzo.ko': 'built-in', 'unknown.ko': 'unresolved',
                                'tran_rhi.ko': 'tran_rhi.ko'})

    def test_never_mix_kernel_versions(self):
        with self.assertRaisesRegex(ValueError, 'vermagic'):
            VERIFY['select'](['atomic_info.ko'], modules('atomic_info'), '5.10', set())
