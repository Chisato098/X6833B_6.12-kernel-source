# SPDX-License-Identifier: GPL-2.0-only
"""Regression checks for the X6833B OrangeFox service log parser."""
from pathlib import Path
import subprocess
import sys
import unittest
from unittest.mock import patch

DLKM = Path(__file__).resolve().parent / 'dlkm'
with patch.object(sys, 'path', [str(DLKM)] + sys.path):
    import fox_guest as guest
    import fox_stage as stage
    import pair


class FoxTests(unittest.TestCase):
    def test_only_the_two_known_rules_can_change(self):
        raw = b'pid and version\n' + stage.BEFORE + b'\nreformat\n' + stage.OLD_END + b'\nHAL\n'
        with patch.object(stage, 'ORIGINAL', pair.sha(raw)):
            updated = stage.update(raw)
            self.assertEqual(updated.replace(stage.AFTER, stage.BEFORE).replace(stage.NEW_END, stage.OLD_END), raw)
            for bad in (raw + b'\n', raw[:-1], updated):
                with self.assertRaises(ValueError):
                    stage.update(bad)
        for bad in (raw + stage.BEFORE, raw + stage.OLD_END, raw.replace(stage.OLD_END, b'')):
            with patch.object(stage, 'ORIGINAL', pair.sha(bad)), self.assertRaises(ValueError):
                stage.update(bad)

    def test_dual_and_incomplete_starts(self):
        # The QEMU guest extracts this function from the actual recovery.
        version = guest.TEE.split(' [')[0]
        rules = (f'/^TEE is ready,/ {{if (index($0,"{version}")==1) tee++; else bad=1}}\n'.encode() +
                 stage.AFTER + b'\n/SFS reformat enabled|Enable sfs reformat|opening admin device/ {bad=1}\n' +
                 stage.NEW_END)
        for status, lines in guest.CASES:
            with self.subTest(lines=lines):
                result = subprocess.run(['awk', rules.decode()], input='\n'.join(lines), text=True)
                self.assertEqual(result.returncode, status)

    def test_guest_results_require_the_control_and_no_failure(self):
        result = f'FOX-OLD:dual-rejected\nFOX-CHECKS:{len(guest.CASES) + 3}\n'
        guest.validate(result)
        for bad in ('', result * 2, result + 'FOX-FAIL', result.split('\n', 1)[1]):
            with self.assertRaises(ValueError):
                guest.validate(bad)
