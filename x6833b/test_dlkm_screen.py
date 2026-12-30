# SPDX-License-Identifier: GPL-2.0-only
"""Screen diagnostic: test the shipped filters and fail-closed checks offline."""
from pathlib import Path
import runpy
import struct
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
        self.assertNotIn('@ABI@', script)
        self.assertIn('uji=X6833B-LAYAR2', script)
        self.assertIn('status=LAYAR2_SELESAI', script)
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

    @staticmethod
    def hints(bits, data):
        words = subprocess.check_output(['od', '-An', '-v', '-tu2'], input=data)
        output = subprocess.check_output(['awk', '-v', f'bits={bits}', '-f', DLKM / 'screen/abi.awk'],
                                         input=words).decode().splitlines()
        if output.pop() != f'abi_bytes={len(data)}':
            raise AssertionError('incomplete scan')
        return output

    def test_arm_mov_pairs_and_abi_width(self):
        # Include a Thumb MOVW spanning two od lines and a split A64 pair.
        a64 = bytes(12) + struct.pack('<III', 0x528c88a1, 0xd503201f, 0x72b81501)
        arm = struct.pack('<II', 0xe3061445, 0xe34c1088)
        thumb = bytes(14) + struct.pack('<4H', 0xf246, 0x419a, 0xf2cc, 0x0114)
        for bits, data, cmd, via in ((64, a64, 'c0a86445', 'w'), (32, arm, 'c0886445', 'arm'),
                                     (32, thumb, 'c014649a', 'thumb')):
            with self.subTest(via=via):
                hits = self.hints(bits, data)
                self.assertEqual(len(hits), 1)
                self.assertIn(f'cmd=0x{cmd},via={via},count=1', hits[0])
                self.assertEqual(self.hints(96 - bits, data), [])

    def test_do_not_combine_unrelated_registers_or_lengths(self):
        for data in (struct.pack('<II', 0x528c88a1, 0x72b81502),
                     struct.pack('<I20xI', 0x528c88a1, 0x72b81501),
                     struct.pack('<III', 0xc0a96445, 0x4058760a, 0xc0587600)):
            self.assertEqual(self.hints(64, data), [])
        self.assertEqual(self.hints(32, struct.pack('<II', 0x40587600, 0x40587600)),
                         ['abi_hint=VCU_SET,bytes=88,cmd=0x40587600,via=literal,count=2'])

    def test_incomplete_vm_results_fail_publication(self):
        with self.assertRaises(ValueError):
            screen['verify']('X6833B-LAB-OK\nstatus=LAYAR2_SELESAI\n', 'missing')
