# SPDX-License-Identifier: GPL-2.0-only
from pathlib import Path
import runpy
import unittest


AUDIT = runpy.run_path(str(Path(__file__).with_name('audit-recovery.py')))


class RecoveryAuditTest(unittest.TestCase):
    def test_missing_exports_and_aliases_are_visible_even_with_a_same_name(self):
        stock = {'exports': ['old_api', 'common'], 'aliases': ['of:old-binding']}
        result = AUDIT['interface_difference'](stock, {'import': 0},
                                                {'new_api': 0, 'common': 0}, ['of:new-binding'])
        self.assertEqual(result['stock_exports_not_in_candidate'], ['old_api'])
        self.assertEqual(result['candidate_additional_exports'], ['new_api'])
        self.assertEqual(result['stock_aliases_not_in_candidate'], ['of:old-binding'])
        self.assertEqual(result['candidate_import_count'], 1)

    def test_every_held_driver_has_a_specific_explanation(self):
        self.assertFalse(AUDIT['RECOVERY']['ANDROID']['HOLD'] - AUDIT['HOLD_NOTES'].keys())

    def test_checked_in_matrix_covers_the_full_recovery_inventory_once(self):
        path = Path(__file__).with_name('RECOVERY-COVERAGE.md')
        rows = [line.split('`')[1] for line in path.read_text().splitlines()
                if line.startswith('| `')]
        auto, extra = AUDIT['RECOVERY']['inventory_names']()
        self.assertEqual(rows, sorted(auto + extra))
        self.assertEqual(len(rows), len(set(rows)))

    def test_legacy_autok_is_not_mislabeled_as_a_completed_standalone_port(self):
        note = AUDIT['UNRESOLVED_NOTES']['mtk-mmc-autok.ko']
        self.assertIn('internally', note)
        self.assertIn('not reproduced or claimed equivalent', note)

    def test_markdown_distinguishes_stock_rows_from_the_dependency_expanded_file_count(self):
        report = {'reference': AUDIT['RECOVERY']['REFERENCE'], 'stock_files': 209,
                  'stock_load_entries': 199, 'staged_module_files': 188,
                  'staged_symbol_versions': 9037, 'status_counts': {'unresolved': 18},
                  'modules': {'missing.ko': {'candidate': 'unresolved', 'status': 'unresolved',
                                             'note': 'No validated candidate.'}}}
        text = AUDIT['markdown'](report)
        self.assertIn('209 stock files / 199 stock load entries', text)
        self.assertIn('188 staged 6.12 files', text)
        self.assertIn('not a complete or hardware-validated recovery', text)
