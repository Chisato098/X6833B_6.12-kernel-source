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

    def test_composite_driver_is_linked_once_not_as_three_modules(self):
        names, kbuild = BUILD['build_layout'](['aw8624', 'aw862xx', 'haptic_nv'],
                                             'aw862xx_haptic', [Path('haptic_nv.h')])
        self.assertEqual(names, ['aw862xx_haptic'])
        self.assertEqual(kbuild, 'obj-m := aw862xx_haptic.o\n'
                         'aw862xx_haptic-y := aw8624.o aw862xx.o haptic_nv.o\n')

    def test_composite_names_and_headers_cannot_inject_kbuild_or_overwrite(self):
        for name in ('a', '../escape', 'a b', 'a;id', ''):
            with self.subTest(name=name), self.assertRaises(ValueError):
                BUILD['build_layout'](['a', 'b'], name)
        for headers in ([Path('a.c')], [Path('a.h'), Path('nested/a.h')], [Path('a b.h')]):
            with self.subTest(headers=headers), self.assertRaises(ValueError):
                BUILD['build_layout'](['a'], None, headers)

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

    def test_explicit_bsp_header_roots_do_not_change_default_build_layout(self):
        self.assertEqual(BUILD['include_flags']([]), '')
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            self.assertEqual(BUILD['include_flags']([root]), 'ccflags-y += -I' + str(root) + '\n')

    def test_include_roots_cannot_inject_kbuild_or_silently_use_a_missing_directory(self):
        for root in (Path('relative'), Path('/missing-header-root-x6833b'),
                     Path('/tmp/$(shell id)'), Path('/tmp/a\nobj-m:=bad.o')):
            with self.subTest(root=root), self.assertRaises(ValueError):
                BUILD['include_flags']([root])
