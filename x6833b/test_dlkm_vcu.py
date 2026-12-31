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
    import codec_guest
    import pair
    import vcu_guest


class VcuTest(unittest.TestCase):
    def test_query_abi_must_match_each_service_start(self):
        prefix = 'X6833B VCU: '
        init = prefix + 'INIT bytes=28 legacy='
        service = (init + '1\n') * 2
        codec_guest.validate_queries(service, True)
        matrix = ''.join(f'{init}{abi}\n{prefix}stale query channel={ch} bytes={size}\n'
                         for abi, ch, size in ((1, 1, 40), (1, 3, 40), (0, 1, 32), (0, 3, 24))) * 2
        codec_guest.validate_queries(matrix)
        for bad in (service, matrix.replace('bytes=40', 'bytes=32'), matrix.replace('legacy=0', 'legacy=1'),
                    matrix.replace('channel=3', 'channel=1', 1), matrix + service):
            with self.assertRaises(ValueError):
                codec_guest.validate_queries(bad)
        with self.assertRaises(ValueError):
            codec_guest.validate_queries(matrix, True)

    def test_v753_requires_real_tables_and_a_new_service(self):
        rows = ('CODEC_SERVICE:enc=0 sizes=0 rows=28 avc=1 raw=19\n'
                'CODEC_SERVICE:enc=0 sizes=1 rows=8 avc=1 raw=0\n'
                'CODEC_SERVICE:enc=1 sizes=0 rows=19 avc=1 raw=14\n'
                'CODEC_SERVICE:enc=1 sizes=1 rows=2 avc=1 raw=0\n')
        good = ''.join(f'mtk_vcu_open name: v3avpud pid {n} tgid {n}\nDAEMON_START:{n}\n{rows}'
                       f'mtk_vcu_release name: v3avpud pid {n} open_cnt 1\nDAEMON_STOP:{n}\n'
                       for n in (1, 2))
        codec_guest.validate_service(good, {})
        lifecycle = good
        for n in (1, 2):
            ack = ''.join(f'LIFE_ACK:cmd={cmd} bytes=32 callbacks=4\n'
                          for cmd in ('a000', 'a005', 'a004', 'a003'))
            ack += ('LIFE_ACK:cmd=1000 bytes=24 callbacks=3\n'
                    'LIFE_ACK:cmd=1003 bytes=16 callbacks=3\n'
                    f'LIFE_COUNTS:0 {5*n} {5*n} {5*n} {4*n} {n} 0\n')
            lifecycle = lifecycle.replace(f'DAEMON_STOP:{n}', ack + f'DAEMON_STOP:{n}')
        codec_guest.validate_service(lifecycle, {}, lifecycle=True)
        for bad in (good, lifecycle.replace('cmd=a005', 'cmd=a003'),
                    lifecycle.replace('callbacks=4', 'callbacks=3'),
                    lifecycle.replace('10 10 10', '10 9 10'), lifecycle.replace('8 2 0', '8 2 1')):
            with self.assertRaises(ValueError):
                codec_guest.validate_service(bad, {}, lifecycle=True)
        for bad in (good.replace('pid 2', 'pid 1'), good.replace('rows=28', 'rows=0'),
                    good.replace('raw=14', 'raw=0'), good.replace('avc=1', 'avc=0'),
                    good.replace('DAEMON_STOP:1', ''), good + 'vcu ipi 1 ack time out !0',
                    good + 'vcu_ipi_send: VCU is not running', good + 'Fatal signal 6'):
            with self.assertRaises(ValueError):
                codec_guest.validate_service(bad, {})

    def test_codec_control_is_distinct_from_success(self):
        split = {'mtk-vcodec-dec.ko': 'a' * 64}
        btf = 'a' * 64 + '  /sys/kernel/btf/mtk_vcodec_dec\n'
        fail = ('vcu ipi 1 ack time out !0\nvpud killed IPI fail\nmsg_id=A100 status=-5\n')
        for baseline in (True, False):
            text = btf
            for bits in (32, 64):
                if baseline:
                    text += fail + f'CODEC_CONTROL:bits={bits} msg=A100 timeout=1 signal=9\n'
                for abi in ((0,) if baseline else (1, 0)):
                    if abi:
                        text += f'CODEC_RECOVERY:bits={bits} enc=0 malformed=9 contexts=4 extra=1\n'
                    text += f'CODEC_PASS:bits={bits} legacy={abi} enc=0 formats=128 sizes=128\n'
                    if abi:
                        text += f'CODEC_RECOVERY:bits={bits} enc=1 malformed=9 contexts=2 extra=1\n'
                    text += f'CODEC_PASS:bits={bits} legacy={abi} enc=1 formats=64 sizes=64\n'
            codec_guest.validate(text, split, baseline)
            with self.assertRaises(ValueError):
                codec_guest.validate(text, split, not baseline)
            for bad in (text + fail, text.replace(btf, ''), text.replace('sizes=128', 'sizes=127'),
                        text.replace('bits=64', 'bits=32'), text + 'CODEC_FAIL:line=1\n',
                        text + 'Unknown symbol', text + 'Call trace:'):
                with self.assertRaises(ValueError):
                    codec_guest.validate(bad, split, baseline)

    def test_guest_cannot_enter_target_bundle(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            for variant in ('guest', 'guest-life'):
                (root / 'build.json').write_text(json.dumps({'vcu': variant}))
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
