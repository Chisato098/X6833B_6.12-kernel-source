# SPDX-License-Identifier: GPL-2.0-only
"""Regression checks for the TEST11 backlight change and recovery report."""
import hashlib
from pathlib import Path
import struct
import subprocess
import sys
import unittest
from unittest.mock import patch

DLKM = Path(__file__).resolve().parent / 'dlkm'
with patch.object(sys, 'path', [str(DLKM)] + sys.path):
    import backlight
    import backlight_guest as pwm


class BacklightTest(unittest.TestCase):
    def test_node_and_symbol_are_the_only_edits(self):
        node = b'\0\0\0\1mtk-leds\0'
        symbol = b'/soc/mtk-leds\0'
        props = b'mediatek,pwm-leds\0lcd-backlight\0mtk_leds\0'
        original = node + props + symbol
        result = backlight.restore(original)
        self.assertEqual(result, b'\0\0\0\1mtk_leds\0' + props + b'/soc/mtk_leds\0')
        for invalid in (result, node, symbol, node * 2, original + symbol, original + b'/soc/mtk_leds\0',
                        original.replace(b'/soc/', b'/bus/'), original.replace(b'\1', b'\2')):
            with self.subTest(invalid=invalid), self.assertRaises(ValueError):
                backlight.restore(invalid)

    def test_plain_recovery_entry(self):
        old = {'keep': (backlight.REPACK['add_header']('keep', 24), b'')}
        check = (DLKM / 'cek11').read_bytes()
        subprocess.run(['sh', '-n'], input=check, check=True)
        records = backlight.add_check(old, check)
        self.assertEqual(list(records), ['keep', 'cek11'])
        self.assertEqual(records['keep'], old['keep'])
        hdr, script = records['cek11']
        self.assertEqual(int(hdr[14:22], 16), 0o100644)
        self.assertEqual(int(hdr[54:62], 16), len(check))
        self.assertEqual(script, check)
        with self.assertRaises(ValueError):
            backlight.add_check(records, check)
        with self.assertRaises(ValueError):
            backlight.add_check({'collision': (hdr, b'')}, check)

    def test_only_avb_digest_can_change(self):
        def sample(data):
            salt = bytes.fromhex(backlight.SALT)
            digest = hashlib.sha256(salt + data).digest()
            desc = b'vendor_boot' + salt + digest
            footer = struct.pack('>4sIIQQQ28x', b'AVBf', 1, 0, len(data), len(data), 512)
            return data + desc.rjust(463, b'\0').ljust(1024, b'\0') + footer

        base, test = sample(b'old'), sample(b'new')
        backlight.check_footer(base, test, 3)
        for offset in (0, 3, 398, 424, 438, 462, 478, 768, -64, -1):
            broken = bytearray(test)
            broken[offset] ^= 1
            with self.subTest(offset=offset), self.assertRaises(ValueError):
                backlight.check_footer(base, broken, 3)
        with self.assertRaises(ValueError):
            backlight.check_footer(base, test, 4)

    def test_pwm_requires_real_path_and_duty_cycle(self):
        good = '/sys/devices/platform/soc/soc:mtk_leds/leds/lcd-backlight/brightness\n'
        for level, duty in ((1638, 15754), (409, 3933), (2047, 19687), (0, 0), (1638, 15754),
                            (4095, 39385), (1, 9), (409, 3933)):
            state = 'enabled ' if level else ''
            good += (f'READBACK:{level}\n pwm-0   (lcd-backlight       ): requested {state}'
                     f'period: 39385 ns duty: {duty} ns polarity: normal\n')
        pwm.check_pwm(good, 'mtk_leds')
        for before, after in (('mtk_leds', 'mtk-leds'), ('19687', '19688'), ('READBACK:0', 'READBACK:1'),
                              ('requested period', 'requested enabled period'), ('39385', '39386')):
            with self.subTest(before=before), self.assertRaises(ValueError):
                pwm.check_pwm(good.replace(before, after, 1), 'mtk_leds')

        fixed = good.replace('duty: 9 ns', 'duty: 19 ns')
        for width in (1024, 255, 1279, 1024, 2560, 1, 255):
            fixed += ('mtk_disp_pwm_apply rate[3dfd240] clk_div[0] div[3b9aca00] '
                      f'high_width[{width}] value[{(width << 16) | 2559}] period[2559]\n')
        pwm.check_pwm(fixed, 'mtk_leds', True)
        for before, after in (('duty: 19 ns', 'duty: 9 ns'), ('READBACK:1\n', 'READBACK:2\n'),
                              ('high_width[1]', 'high_width[0]'), ('68095', '2559'), ('3dfd240', '1')):
            with self.subTest(before=before), self.assertRaises(ValueError):
                pwm.check_pwm(fixed.replace(before, after, 1), 'mtk_leds', True)
