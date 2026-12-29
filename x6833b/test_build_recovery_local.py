# SPDX-License-Identifier: GPL-2.0-only
from pathlib import Path
import runpy
import tempfile
import unittest
from unittest.mock import patch


BUILD = runpy.run_path(str(Path(__file__).with_name('build-recovery-local.py')))


class IncrementalRecoveryBuildTest(unittest.TestCase):
    def test_kernel_api_drivers_and_tests_remain_separate_modules(self):
        names = BUILD['source_names']([Path('mtk_chg_det.c'), Path('chg-det-test.c')])
        self.assertEqual(names, ['mtk_chg_det', 'chg-det-test'])

    def test_rejects_ambiguous_or_unsafe_names(self):
        for inputs in ([], [Path('a.c'), Path('nested/a.c')], [Path('a.ko')],
                       [Path('a b.c')], [Path('a;c.c')]):
            with self.subTest(inputs=inputs), self.assertRaises(ValueError):
                BUILD['source_names'](inputs)

    def test_unprepared_kernel_never_falls_back_to_a_full_build(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            (root / 'scripts').mkdir()
            (root / 'Makefile').touch()
            (root / 'scripts/Makefile.build').touch()
            with patch('subprocess.run') as make:
                with self.assertRaisesRegex(ValueError, 'prepared matching kernel artifacts'):
                    BUILD['build'](root, root / 'missing', root, root / 'new', [Path('a.c')], 2)
                make.assert_not_called()
