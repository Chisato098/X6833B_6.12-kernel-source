# SPDX-License-Identifier: GPL-2.0-only
from pathlib import Path
import runpy
import unittest


RUNTIME = runpy.run_path(str(Path(__file__).with_name('tests') / 'remaining17-run.py'))


class RemainingRuntimeTest(unittest.TestCase):
    def test_toybox_color_reset_does_not_hide_the_result_marker(self):
        raw = '\x1b[32m[1.0]\x1b[0m kernel\n\x1b[0mDRIVERS result=0\nTEST-END\n'
        cleaned = RUNTIME['clean_log'](raw)
        self.assertEqual(cleaned, '[1.0] kernel\nDRIVERS result=0\nTEST-END\n')
        self.assertEqual(cleaned.splitlines().count('DRIVERS result=0'), 1)

    def test_color_normalization_never_removes_a_warning_or_failure(self):
        raw = '\x1b[31mWARNING: CPU\x1b[0m: 3\n BUG: bad state\nDRIVERS result=1\n'
        cleaned = RUNTIME['clean_log'](raw)
        self.assertIn('WARNING: CPU: 3', cleaned)
        self.assertIn(' BUG: bad state', cleaned)
        self.assertIn('DRIVERS result=1', cleaned)
        self.assertEqual(RUNTIME['clean_log']('plain diagnostic\n'), 'plain diagnostic\n')
