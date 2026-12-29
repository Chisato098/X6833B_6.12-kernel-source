# SPDX-License-Identifier: GPL-2.0-only
from pathlib import Path
import runpy
import stat
import tempfile
import unittest
from types import SimpleNamespace
from unittest.mock import patch


BUILD = runpy.run_path(str(Path(__file__).with_name('build-recovery-local.py')))


class IncrementalRecoveryBuildTest(unittest.TestCase):
    def test_provider_override_is_explicit_and_preserves_every_export_field(self):
        old = SimpleNamespace(path=Path('/baseline/adapter_class.ko'), release='6.12', vermagic='6.12 SMP')
        new = SimpleNamespace(path=Path('/candidate/adapter_class.ko'), release='6.12', vermagic='6.12 SMP')
        export = {'operation': (0x1234, 'EXPORT_SYMBOL_GPL', 'NAMESPACE')}
        inventory = {'adapter_class': [old, new]}
        BUILD['apply_provider_overrides'](inventory, [new.path], '6.12', lambda p: new, lambda p: export)
        self.assertEqual(inventory, {'adapter_class': [new]})
        for altered in ({}, {'operation': (0x4321, 'EXPORT_SYMBOL_GPL', 'NAMESPACE')},
                        {'operation': (0x1234, 'EXPORT_SYMBOL', 'NAMESPACE')},
                        {'operation': (0x1234, 'EXPORT_SYMBOL_GPL', '')}):
            with self.subTest(altered=altered), self.assertRaisesRegex(ValueError, 'export ABI'):
                BUILD['apply_provider_overrides']({'adapter_class': [old]}, [new.path], '6.12',
                    lambda p: new, lambda p: export if p == old.path else altered)

    def test_provider_override_refuses_unknown_duplicate_release_and_magic(self):
        path = Path('/candidate/a.ko')
        module = SimpleNamespace(path=path, release='6.12', vermagic='6.12 SMP')
        with self.assertRaisesRegex(ValueError, 'existing matching'):
            BUILD['apply_provider_overrides']({}, [path], '6.12', lambda p: module)
        with self.assertRaisesRegex(ValueError, 'existing matching'):
            BUILD['apply_provider_overrides']({'a': [module]}, [path], '5.10', lambda p: module)
        with self.assertRaisesRegex(ValueError, 'duplicate'):
            BUILD['apply_provider_overrides']({'a': [module]}, [path, path], '6.12', lambda p: module, lambda p: {})
        other = SimpleNamespace(path=path, release='6.12', vermagic='6.12 PREEMPT')
        with self.assertRaisesRegex(ValueError, 'vermagic'):
            BUILD['apply_provider_overrides']({'a': [other]}, [path], '6.12', lambda p: module, lambda p: {})

    def test_matching_generator_retains_android_stable_mode_as_one_make_argument(self):
        self.assertEqual(BUILD['generator_flags'](None), [])
        with tempfile.TemporaryDirectory(dir='/tmp/opencode') as temp:
            generator = Path(temp) / 'gendwarfksyms'
            generator.write_text('#!/bin/sh\nexit 0\n')
            with self.assertRaises(ValueError):
                BUILD['generator_flags'](generator)
            generator.chmod(stat.S_IRUSR | stat.S_IWUSR | stat.S_IXUSR)
            self.assertEqual(BUILD['generator_flags'](generator),
                             ['gendwarfksyms=' + str(generator) + ' --stable'])
        for path in (Path('relative'), Path('/missing-generator'), Path('/tmp/$(shell id)')):
            with self.subTest(path=path), self.assertRaises(ValueError):
                BUILD['generator_flags'](path)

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
