# SPDX-License-Identifier: GPL-2.0-only
from pathlib import Path
import runpy
import unittest
from unittest.mock import patch


RECOVERY = runpy.run_path(str(Path(__file__).with_name('stage-recovery.py')))
Module = RECOVERY['REPORT']['Module']


def module(name, depends=()):
    return Module(Path(name + '.ko'), 'test', depends)


class RecoveryStageTest(unittest.TestCase):
    def test_full_reference_includes_ten_files_outside_the_load_list(self):
        auto, extra = RECOVERY['inventory_names']()
        self.assertEqual((len(auto), len(extra), len(set(auto + extra))), (199, 10, 209))
        self.assertIn('mtk_chg_det.ko', extra)
        self.assertIn('mcDrvModule.ko', auto)
        self.assertIn('mtk-mmc-autok.ko', auto)

    def test_optional_files_are_packaged_but_not_automatically_loaded(self):
        mods = {'storage': module('storage'), 'consumer': module('consumer', ('storage',)),
                'optional': module('optional'), 'mtk_chg_det': module('mtk_chg_det')}
        rows = {n + '.ko': n + '.ko' for n in ('consumer', 'optional', 'mtk_chg_det')}
        rows.update({'missing.ko': 'unresolved', 'builtin.ko': 'built-in'})
        android = dict(RECOVERY['ANDROID'], EARLY=['storage'])
        report = dict(RECOVERY['REPORT'], STORAGE_ROOTS=['storage'])
        with patch.dict(RECOVERY['plan'].__globals__, ANDROID=android, REPORT=report):
            auto, optional = RECOVERY['plan'](mods, rows, ['consumer.ko', 'missing.ko', 'builtin.ko'],
                                               ['optional.ko', 'mtk_chg_det.ko'])
        self.assertEqual(auto, ['storage', 'consumer'])
        self.assertEqual(optional, ['optional'])

    def test_held_provider_cannot_sneak_in_via_a_dependency(self):
        mods = {'storage': module('storage'), 'consumer': module('consumer', ('mtk_chg_det',)),
                'mtk_chg_det': module('mtk_chg_det')}
        android = dict(RECOVERY['ANDROID'], EARLY=['storage'])
        report = dict(RECOVERY['REPORT'], STORAGE_ROOTS=['storage'])
        with patch.dict(RECOVERY['plan'].__globals__, ANDROID=android, REPORT=report):
            with self.assertRaisesRegex(ValueError, 'held recovery module'):
                RECOVERY['plan'](mods, {'consumer.ko': 'consumer.ko'}, ['consumer.ko'], [])

    def test_factory_usb_and_foursemi_cannot_be_roots_or_dependency_providers(self):
        for name in ('usb_meta', 'fs3xxx_haptic', 'spmi-mtk-pmif', 'tran_fastcharge_voltage',
                     'mtk_gpueb', 'gpueb', 'meta'):
            with self.subTest(name=name):
                key = RECOVERY['normalize'](name)
                mods = {'storage': module('storage'), key: module(name)}
                android = dict(RECOVERY['ANDROID'], EARLY=['storage'])
                report = dict(RECOVERY['REPORT'], STORAGE_ROOTS=['storage'])
                rows = {name + '.ko': name + '.ko'}
                with patch.dict(RECOVERY['plan'].__globals__, ANDROID=android, REPORT=report):
                    self.assertEqual(RECOVERY['plan'](mods, rows, [name + '.ko'], []),
                                     (['storage'], []))
                    self.assertEqual(RECOVERY['plan'](mods, rows, [], [name + '.ko']),
                                     (['storage'], []))
                    mods['consumer'] = module('consumer', (key,))
                    with self.assertRaisesRegex(ValueError, 'held recovery module'):
                        RECOVERY['plan'](mods, {'consumer.ko': 'consumer.ko'}, ['consumer.ko'], [])

    def test_a_held_soft_pre_dependency_is_also_rejected(self):
        mods = {'storage': module('storage'), 'mtk_chg_det': module('mtk_chg_det'),
                'consumer': Module(Path('consumer.ko'), 'test', (), (), (),
                                   ('pre: mtk_chg_det',))}
        android = dict(RECOVERY['ANDROID'], EARLY=['storage'])
        report = dict(RECOVERY['REPORT'], STORAGE_ROOTS=['storage'])
        with patch.dict(RECOVERY['plan'].__globals__, ANDROID=android, REPORT=report):
            with self.assertRaisesRegex(ValueError, 'held recovery module'):
                RECOVERY['plan'](mods, {'consumer.ko': 'consumer.ko'}, ['consumer.ko'], [])
