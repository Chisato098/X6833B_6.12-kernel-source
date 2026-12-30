# SPDX-License-Identifier: GPL-2.0-only
"""Local validation of the two VCU build modes and the runtime pass criteria."""
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

DLKM = Path(__file__).resolve().parent / 'dlkm'
with patch.object(sys, 'path', [str(DLKM)] + sys.path):
    import pair
    import vcu_guest


class VcuTest(unittest.TestCase):
    def test_guest_cannot_enter_target_bundle(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / 'build.json').write_text(json.dumps({'vcu': 'guest'}))
            with self.assertRaisesRegex(ValueError, 'VCU variant'):
                pair.replace_vcu(root / 'bundle', root, root / 'out')
            self.assertFalse((root / 'out').exists())

    def test_abi_matrix_is_exact(self):
        split = {'mtk-vcu.ko': '0' * 64, 'vcu_peer.ko': '1' * 64}
        btf = '0' * 64 + '  /sys/kernel/btf/mtk_vcu\n' + '1' * 64 + '  /sys/kernel/btf/vcu_peer\n'
        exchanges = ''.join(f'VCU_PASS:bits={b} bytes={s} id={i}\n' for b in [32, 64]
                            for i in [1, 2, 3] for s in [88, 72])
        good = btf + exchanges
        vcu_guest.validate(good, split)
        for bad in [exchanges, good + exchanges, good.replace('bits=32', 'bits=64'),
                    good.replace('bytes=88', 'bytes=72'), good.replace('id=3', 'id=1'),
                    good + '[VCU] Invalid cmd_number 0xc058760a.', good + '[VCU] Unknown cmd 0x40587600',
                    good + 'vcu ipi 1 ack time out', good + 'VCU_FAIL:82', good + 'X6833B-LAB-FAIL']:
            with self.subTest(case=bad[-60:]), self.assertRaises(ValueError):
                vcu_guest.validate(bad, split)
