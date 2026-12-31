# SPDX-License-Identifier: GPL-2.0-only
"""Exercise Android text metadata without a build tree or hardware."""
from pathlib import Path
import runpy
import unittest
from unittest.mock import patch


STAGE = runpy.run_path(str(Path(__file__).with_name('stage-android.py')))
Module = STAGE['REPORT']['Module']


def module(name, deps=(), soft=(), aliases=()):
    return Module(Path(name + '.ko'), 'test', deps, aliases, (), soft)


class AndroidStageTest(unittest.TestCase):
    def test_dependency_order(self):
        mods = {m.path.stem: m for m in [module('root', ('a', 'b')), module('a', ('b',)),
                                        module('b')]}
        self.assertEqual(STAGE['ordered'](mods, ['root', 'a']), ['b', 'a', 'root'])
        self.assertEqual(STAGE['ordered'](mods, ['root'], ['a', 'b']), ['root'])
        for broken in [{'root': module('root', ('missing',))},
                       {'root': module('root', ('root',))}]:
            with self.assertRaisesRegex(ValueError, 'cycle or missing provider'):
                STAGE['ordered'](broken, ['root'])

    def test_soft_dependencies(self):
        mod = module('root', soft=('pre: first second post: last',))
        self.assertEqual(list(STAGE['soft_edges'](mod)),
                         [('pre:', 'first'), ('pre:', 'second'), ('post:', 'last')])
        mods = {m.path.stem: m for m in [mod, module('first'), module('second'), module('last')]}
        self.assertEqual(STAGE['ordered'](mods, ['root']), ['first', 'second', 'root'])
        for rule in ['first', 'pre: /unsafe', 'pre: first unknown:', 'pre: first/second']:
            with self.subTest(rule=rule), self.assertRaisesRegex(ValueError, 'invalid soft'):
                list(STAGE['soft_edges'](module('root', soft=(rule,))))

    def test_metadata_reverse_hard_deps_and_retire_early_paths(self):
        mods = {m.path.stem: m for m in [module('root', ('early', 'a', 'b'),
                                                ('pre: early a post: b',),
                                                ('platform:root', 'descriptive alias')),
                                        module('early'), module('a'), module('b')]}
        files, external, skipped = STAGE['metadata'](
            mods, ['a', 'b', 'root'], ['root'], '/vendor_dlkm/lib/modules', ['early'])
        self.assertEqual(files['modules.dep'][-1],
                         '/vendor_dlkm/lib/modules/root.ko: /vendor_dlkm/lib/modules/b.ko '
                         '/vendor_dlkm/lib/modules/a.ko')
        self.assertEqual(files['modules.load'], ['root.ko'])
        self.assertEqual(files['modules.softdep'], ['softdep root pre: a', 'softdep root post: b'])
        self.assertEqual(files['modules.alias'], ['alias platform:root root'])
        self.assertEqual(external, {'root.ko': ['early.ko']})
        self.assertEqual(skipped, [['root.ko', 'descriptive alias']])
        self.assertNotIn(' /lib/modules/', '\n'.join(sum(files.values(), [])))
        self.assertFalse(any(line.startswith('/lib/modules/') for line in files['modules.dep']))

    def test_metadata_rejects_unassigned_modules(self):
        mods = {'root': module('root', ('missing',))}
        with self.assertRaisesRegex(ValueError, 'unassigned provider'):
            STAGE['metadata'](mods, ['root'], ['root'], '/lib/modules')
        mods['root'] = module('root', soft=('post: missing',))
        with self.assertRaisesRegex(ValueError, 'unassigned soft'):
            STAGE['metadata'](mods, ['root'], ['root'], '/lib/modules')
        for keys, auto, previous in [(['root', 'root'], ['root'], []),
                                      (['root'], ['unknown'], []),
                                      (['root'], ['root'], ['root'])]:
            with self.assertRaisesRegex(ValueError, 'duplicate or unassigned'):
                STAGE['metadata'](mods, keys, auto, '/lib/modules', previous)

    def test_rc_only_has_providers_guaranteed_by_vendor_triggers(self):
        mods = {m.path.stem: m for m in [module('wmt_drv'), module('connfem'),
                module('wmt_chrdev_wifi', ('wmt_drv',)),
                module('wlan_drv_gen4m_6789', ('wmt_drv', 'wmt_chrdev_wifi', 'cfg80211'))]}
        rc = list(mods)
        STAGE['validate_rc'](mods, rc, ['cfg80211'])
        with self.assertRaisesRegex(ValueError, 'unsafe insmod order'):
            STAGE['validate_rc'](mods, rc, [])
        mods['connfem'] = module('connfem', ('wmt_drv',))
        with self.assertRaisesRegex(ValueError, 'unsafe insmod order'):
            STAGE['validate_rc'](mods, rc, ['cfg80211'])

    def test_full_stock_inventory_includes_rc_and_optional(self):
        lists = STAGE['VERIFY']['stock_lists']()
        all_vendor = set().union(*(set(lists['vendor_dlkm.' + name])
                                  for name in ['load', 'insmod', 'optional']))
        self.assertEqual(len(all_vendor), 202)
        self.assertIn('read_ahead.ko', lists['vendor_dlkm.optional'])
        self.assertIn('dev_gc.ko', lists['vendor_dlkm.insmod'])

    def test_wmt_is_only_guaranteed_on_ready_yes(self):
        mods = {'bt_drv_connac1x': module('bt_drv_connac1x', ('wmt_drv',)),
                'wmt_drv': module('wmt_drv', ('btif_drv', 'connadp'))}
        ready = ['btif_drv', 'connadp']
        self.assertEqual(STAGE['validate_rc'](mods, list(mods), ready),
                         {'bt_drv_connac1x': ['wmt_drv']})
        self.assertEqual(STAGE['validate_rc'](mods, ['bt_drv_connac1x'], ready + ['wmt_drv']), {})
        for other in ('connfem', 'dev_gc', 'something_else'):
            mods[other] = module(other, ('wmt_drv',))
            with self.assertRaisesRegex(ValueError, 'unsafe insmod order'):
                STAGE['validate_rc'](mods, ['wmt_drv', other], ready)

    def test_unvalidated_candidates_cannot_enter_automatic_staging(self):
        for name in ('mtk-scp-audio', 'shrink_slabd', 'mtk_chg_det', 'aw862xx_haptic',
                     'usb_meta', 'fs3xxx_haptic', 'spmi-mtk-pmif', 'tran_fastcharge_voltage',
                     'mtk_gpueb', 'gpueb', 'meta', 'look_around', 'trans_sched', 'fair', 'vcp',
                     'dev_gc', 'defrag_gc_ko', 'fpsgo', 'tran_fre', 'pnpmgr'):
            with self.subTest(module=name):
                key = STAGE['normalize'](name)
                self.assertIn(key, STAGE['HOLD'])
                mods = {key: module(name)}
                labels = {label: {} for label in ('vendor_boot.load', 'vendor_dlkm.load',
                                                  'vendor_dlkm.insmod', 'vendor_dlkm.optional')}
                labels['vendor_dlkm.load'][name + '.ko'] = name + '.ko'
                overrides = {'EARLY': [], 'REPORT': dict(STAGE['REPORT'], STORAGE_ROOTS=[])}
                with patch.dict(STAGE['plan'].__globals__, overrides):
                    self.assertEqual(STAGE['plan'](mods, {'stock': labels}), ([], [], [], []))
                    for label in ('vendor_dlkm.insmod', 'vendor_dlkm.optional'):
                        labels[label] = labels['vendor_dlkm.load']
                        labels['vendor_dlkm.load'] = {}
                        self.assertEqual(STAGE['plan'](mods, {'stock': labels}), ([], [], [], []))
                        labels['vendor_dlkm.load'] = labels[label]
                        labels[label] = {}
                    mods['consumer'] = module('consumer', (key,))
                    labels['vendor_dlkm.load']['consumer.ko'] = 'consumer.ko'
                    with self.assertRaisesRegex(ValueError, 'held driver was added via a dependency'):
                        STAGE['plan'](mods, {'stock': labels})
