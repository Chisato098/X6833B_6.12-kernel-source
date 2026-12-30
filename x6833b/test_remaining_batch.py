# SPDX-License-Identifier: GPL-2.0-only
from pathlib import Path
import runpy
import unittest


BATCH = runpy.run_path(str(Path(__file__).with_name('build-remaining-batch.py')))


class RemainingBatchTest(unittest.TestCase):
    def test_dependency_layers_precede_consumers_and_include_transitive_providers(self):
        specs = {'factory': {'candidate_providers': ['policy']},
                 'policy': {'candidate_providers': ['aging']}, 'aging': {}, 'independent': {}}
        self.assertEqual(BATCH['build_layers'](specs),
                         [['aging', 'independent'], ['policy'], ['factory']])
        self.assertEqual(BATCH['candidate_dependencies'](specs, 'factory'), {'policy', 'aging'})

    def test_diamond_contains_no_duplicate_providers(self):
        specs = {'a': {'candidate_providers': ['b', 'c']}, 'b': {'candidate_providers': ['d']},
                 'c': {'candidate_providers': ['d']}, 'd': {}}
        self.assertEqual(BATCH['candidate_dependencies'](specs, 'a'), {'b', 'c', 'd'})
        self.assertEqual(BATCH['build_layers'](specs), [['d'], ['b', 'c'], ['a']])

    def test_cycles_and_unknown_providers_are_rejected_before_any_build(self):
        for specs in ({'a': {'candidate_providers': ['a']}},
                      {'a': {'candidate_providers': ['b']}, 'b': {'candidate_providers': ['a']}},
                      {'a': {'candidate_providers': ['missing']}}):
            with self.subTest(specs=specs), self.assertRaises(ValueError):
                BATCH['build_layers'](specs)

    def test_actual_plan_keeps_all_17_rows_and_no_missing_row_is_a_dummy(self):
        src = Path(__file__).resolve().parents[1]
        specs, missing = BATCH['plan'](src)
        self.assertEqual(len(specs), 17)
        self.assertFalse(missing)
        self.assertFalse(set(specs) & set(missing))
        self.assertEqual(sum(map(len, BATCH['build_layers'](specs))), len(specs))
        self.assertFalse(specs['tran_fp.ko'].get('reference_only', False))
        for name, spec in specs.items():
            with self.subTest(name=name):
                self.assertTrue(all(p.is_file() for p in spec['sources']))

    def test_fingerprint_uses_stock_contract_candidate_without_reference_scheduler(self):
        src = Path(__file__).resolve().parents[1]
        specs, _ = BATCH['plan'](src)
        fp = specs['tran_fp.ko']
        self.assertEqual([p.name for p in fp['sources']], ['tran_fp.c'])
        self.assertEqual(fp['sources'][0].parent.name, 'tran_stock')
        self.assertEqual(fp['providers'], ['mtk_disp_notify.ko'])
        self.assertNotIn('rs4_tee_sched', BATCH['support_plan'](src))
        self.assertNotIn('support_providers', fp)
        self.assertTrue(fp['integration_pending'])

    def test_otg_and_algorithms_share_the_real_usb_owner_dependency(self):
        specs, _ = BATCH['plan'](Path(__file__).resolve().parents[1])
        for name in ('tran_otg.ko', 'mtk_tran_hvdcp20.ko', 'mtk_tran_tc30.ko'):
            with self.subTest(name=name):
                self.assertIn('usb_switch.ko', BATCH['candidate_dependencies'](specs, name))
        for name in ('mtk_tran_hvdcp20.ko', 'mtk_tran_tc30.ko'):
            with self.subTest(name=name):
                spec = specs[name]
                self.assertEqual(len(spec['sources']), 2)
                self.assertIn('tran_fastcharge_algorithm.c', [p.name for p in spec['sources']])
                self.assertIn('mtk_charger_algorithm_class', spec['runtime_support_candidates'])
                self.assertFalse(spec.get('reference_only', False))
