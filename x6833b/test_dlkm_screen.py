# SPDX-License-Identifier: GPL-2.0-only
"""Screen diagnostic: test the shipped filters and fail-closed checks offline."""
from pathlib import Path
import runpy
import subprocess
import sys
import unittest
from unittest.mock import patch

DLKM = Path(__file__).resolve().parent / 'dlkm'
with patch.object(sys, 'path', [str(DLKM)] + sys.path):
    screen = runpy.run_path(str(DLKM / 'screen.py'))


class ScreenTest(unittest.TestCase):
    def test_no_device_changes(self):
        script = screen['diagnostic']().decode('ascii')
        self.assertNotIn('@ROM@', script)
        self.assertIn('mount -t erofs -o ro,nosuid,nodev,noexec', script)
        self.assertIn('unshare -m', script)
        self.assertNotRegex(script, r'(?m)^\s*(insmod|rmmod|modprobe|setprop|reboot|dd|setenforce|blockdev|rm)\b')
        self.assertNotRegex(script, r'>\s*/(dev/block|sys|proc|data)/')
        self.assertIn('STOP=', script)
        self.assertLess(script.index('stop vendor_boot_a'), script.index('mapping vendor_dlkm_a'))
        self.assertLess(script.index('vendor_dlkm_sha256='), script.index('unshare -m'))
        self.assertNotIn('stop modprobe', script)

    def test_event_filter(self):
        fragment = (DLKM / 'screen/layar.sh').read_text()
        code = fragment[fragment.index('events() {'):fragment.index('records=0')]
        sample = ('[   10.000000] [VCU] Invalid cmd_number 0xc058760a.\n' * 50 +
                  '[   15.219000] [VCU] Invalid cmd_number 0x40587600.\n' +
                  '[   15.220000] mali error account=SECRET\n' +
                  '[   15.230000] SurfaceFlinger failure /data/local/SECRET\n' +
                  '[   15.900000] hwcomposer crashed\n' * 20 +
                  '[   54.928266] init: processing action (sys.trans_recovery_reboot=1)\n' +
                  '[   55.015368] avc:  denied  { read write } for name="brightness"\n')
        text = subprocess.check_output(['sh', '-c', code + 'events previous'], input=sample, text=True)
        self.assertNotIn('SECRET', text)
        self.assertNotIn('Invalid cmd_number', text)
        self.assertIn('vcu_get=50,vcu_set=1', text)
        self.assertIn('previous:window=[   10.000000]..[   55.015368]', text)
        self.assertIn('previous:count_boot=20', text)
        self.assertEqual(text.count('hwcomposer crashed'), 12)
        self.assertIn('previous:avc=', text)
        self.assertIn('previous:reboot=', text)

    def test_incomplete_vm_results_fail_publication(self):
        with self.assertRaises(ValueError):
            screen['verify']('X6833B-LAB-OK\nstatus=LAYAR1_SELESAI\n', 'missing')
