# SPDX-License-Identifier: GPL-2.0-only
"""Regression checks for the board LED provider and the DSI/PWM replay."""
from pathlib import Path
import struct
import sys
import unittest
from unittest.mock import patch

DLKM = Path(__file__).resolve().parent / 'dlkm'
with patch.object(sys, 'path', [str(DLKM)] + sys.path):
    import drm_guest
    import led_lab


class LedTest(unittest.TestCase):
    def test_led_core_isolated_from_pwm_and_panel(self):
        files, providers, expected = led_lab.prepare(DLKM.parent.parent)
        self.assertEqual(set(files), {'Kbuild', 'leds-mtk.c', 'leds-mtk.h'})
        self.assertTrue(all(path.is_file() for path in files.values()))
        self.assertEqual(providers, [])
        self.assertEqual(expected, {'leds-mtk'})
        for path in (files['Kbuild'], DLKM / 'drm/Kbuild'):
            self.assertIn('-DCONFIG_LEDS_MT_BRIGHTNESS_HW_CHANGED=1', path.read_text())

    def test_bsp_comparison_only_accepts_log_line_moves(self):
        def mov(line, reg=2):
            return struct.pack('<I', 0x52800000 | (line << 5) | reg)

        def compare(word):
            with patch.object(led_lab, 'functions', side_effect=[{'one': mov(12)}, {'one': word}]):
                led_lab.compare_reference(None, None, 'int a;\npr_info("test");\n')

        compare(mov(2))
        for bad in (mov(2, 3), mov(1), mov(3), b'', mov(2) + mov(2)):
            with self.assertRaises(ValueError):
                compare(bad)

    def test_initial_off_connector_change_and_wake(self):
        values = [2559, 0, 4095, 4095, 1400, 1329, 1400, 1723, 1100, 1723, 0, 0, 0, 1638,
                  0, 0, 1638, 2123, 1638, 2123, 0, 0, 2, 0, 1638]
        start = {32: [1638, 1638, 1638, 0, 0, 1638, 1638, 1638, 2, 0, 0, 1228, 1274], 64: [1228]}
        rows = ['A  /sys/kernel/btf/x6833b_hrt_test', 'B  /sys/kernel/btf/leds_mtk', 'LED_REBOUND']
        rows.append('mtk_disp_pwm_apply rate[3dfd240] clk_div[0] div[3b9aca00] '
                    'high_width[1] value[68095] period[2559]')
        for bits in start:
            rows.extend(f'PQ_PWM:bits={bits} level={v} ns={v * 39385 // 4095}' for v in start[bits] + values)
            rows.append(f'PQ_RECOVERED:bits={bits} timeout=1 alloc=2 relay=3')
            rows.append(f'PQ_GAMMA:bits={bits} rgb=1024 bypass=1 resume=2')
            rows.append(f'PQ_CCORR:bits={bits} resume=2 linear_preserved=1')
            rows.append(f'PQ_PATH:bits={bits} routes=21 hist=6')
        rows += ['PQ_STOP:packets=0 completions=90 waits=105 lut=20 reused=45188 flips=18 error=0', 'PQ_UNLOADED']
        text = '\n'.join(rows)
        self.assertEqual(drm_guest.validate_picture(text, 'A', 'B'), 64)
        for value in ('level=2 ns=19', 'high_width[1]', 'value[68095]', 'level=0 ns=0', 'level=2123',
                      'reused=45188', 'LED_REBOUND',
                      'B  /sys/kernel/btf/leds_mtk', 'PQ_PATH:bits=64', 'packets=0', 'timeout=1', 'waits=105',
                      'flips=18', 'rgb=1024', 'resume=2'):
            with self.assertRaises(ValueError):
                drm_guest.validate_picture(text.replace(value, '?', 1), 'A', 'B')
