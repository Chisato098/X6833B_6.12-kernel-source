# SPDX-License-Identifier: GPL-2.0-only
"""Keep the display experiment isolated from TEST9 and verify its test matrix."""
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

DLKM = Path(__file__).resolve().parent / 'dlkm'
with patch.object(sys, 'path', [str(DLKM)] + sys.path):
    import drm_guest
    import drm_image
    import drm_lab
    import hwc_guest
    import libdrm_guest
    import pair


class DrmTest(unittest.TestCase):
    def test_v753_hwc_discovery_session_and_supervised_shutdown(self):
        btf = 'a' * 64
        for baseline in (False, True):
            good = '\n'.join([
                btf + '  /sys/kernel/btf/x6833b_hrt_test',
                hwc_guest.HWC + '  /vendor/lib64/hwcomposer.mtk_common.so',
                libdrm_guest.LIBDRM + '  /vendor/lib64/libdrm.so',
                f'HWC_PRIMARY:master=1 props={-22 if baseline else 0} planes=15 modes=3',
                'HWC_MODE:0 1080x2460 120', 'HWC_MODE:1 1080x2460 90', 'HWC_MODE:2 1080x2460 60',
                'HWC_FB:dim=1 ccorr=13 linear=1 identity=2048',
                'HWC_READY:session=1 off=1 on=1 destroyed=1', 'HWC_TERM:143',
                'KMS_SYNC_STOP:sessions=1 timelines=34 pending=0 freed=0',
                'KMS_SYNC:presented=0 matrices=0 blanks=2 resumes=1',
                'KMS_HRT:applied=0 released=0 errors=0', 'KMS_STOP:buffers=0', 'HWC_UNLOADED', ''])
            hwc_guest.validate(good, btf, baseline)
            with self.assertRaises(ValueError):
                hwc_guest.validate(good, btf, not baseline)
            for old, new in [('pending=0', 'pending=1'), ('143', '134'), ('resumes=1', 'resumes=0'),
                             ('planes=15', 'planes=30'), ('2048', '1024'), ('destroyed=1', 'destroyed=0'),
                             ('buffers=0', 'buffers=1'), (hwc_guest.HWC, btf), ('HWC_UNLOADED', '')]:
                with self.assertRaises(ValueError):
                    hwc_guest.validate(good.replace(old, new), btf, baseline)
            for crash in ('Fatal signal', 'Scudo ERROR', 'Pointer tag for', 'Call trace:'):
                with self.assertRaises(ValueError):
                    hwc_guest.validate(good + crash, btf, baseline)

    def test_four_separate_builds(self):
        with tempfile.TemporaryDirectory() as name:
            root = Path(name)
            base, providers, mods = drm_lab.prepare(DLKM.parent.parent, root, 'base')
            target, other, board_mods = drm_lab.prepare(DLKM.parent.parent, root, 'target')
            guest, no_providers, peer = drm_lab.prepare(DLKM.parent.parent, root, 'guest')
            replay, deps, hrt = drm_lab.prepare(DLKM.parent.parent, root, 'replay')
            self.assertEqual(len(providers), 26)
            self.assertEqual(providers, other)
            self.assertEqual(providers, deps)
            self.assertEqual(mods, board_mods)
            self.assertEqual(mods, {'mediatek-drm'})
            self.assertEqual(peer, {'x6833b_drm_test'})
            self.assertEqual(hrt, {'x6833b_hrt_test'})
            self.assertEqual(no_providers, [])
            self.assertEqual(sum(n.endswith('.c') for n in base), 81)
            self.assertEqual(target.keys() - base.keys(), {'x6833b_drm.c', 'x6833b_drm.h', 'x6833b_pq.c'})
            self.assertEqual(guest.keys() - target.keys(), {'drm_peer.c'})
            self.assertEqual(replay.keys() - target.keys(),
                             {'drm_replay.c', 'pq_replay.c', 'pq_replay.h', 'replay_aal.c', 'replay_ccorr.c',
                              'replay_color.c', 'replay_gamma.c', 'replay_dither.c', 'kms_replay.h',
                              'replay_ovl.c', 'replay_crtc.c', 'replay_drv.c', 'replay_fence.c'})
            self.assertTrue(target.items() <= replay.items())
            for key in target.keys() & guest.keys():
                self.assertEqual(target[key], guest[key])
            self.assertTrue(all(p.is_file() for p in (replay | guest).values()))

    def test_no_drm_lab_build_can_extend_test9(self):
        with tempfile.TemporaryDirectory() as name:
            root = Path(name)
            (root / 'pair.json').write_text('{}')
            for report in [{'drm': v} for v in ('base', 'target', 'guest', 'replay')] + [
                    {'modules': {n: 'changed'}} for n in (drm_lab.PEER, drm_lab.REPLAY)]:
                (root / 'build.json').write_text(json.dumps(report))
                with self.subTest(report=report), self.assertRaisesRegex(ValueError, 'DRM lab builds'):
                    pair.extend(root, root, root / 'out')
                self.assertFalse((root / 'out').exists())

    def test_virtual_runtime_requires_both_clients_and_cleanup(self):
        btf = 'a' * 64
        good = btf + '  /sys/kernel/btf/x6833b_drm_test\n'
        for bits, layer, panel in [(32, 136, 20), (64, 168, 32)]:
            for case in ('permissions', f'layers={layer}', 'boot-frame', f'panels={panel}', 'prefix-and-dispatch', 'pq=21'):
                good += f'DRM_PASS:bits={bits} {case}\n'
        good += 'DRM_UNLOADED\n'
        drm_guest.validate(good, btf)
        for bad in (good * 2, good.replace('DRM_UNLOADED', ''), good.replace('bits=32', 'bits=64'),
                    good.replace('layers=136', 'layers=168'), good.replace(btf, 'b' * 64),
                    good.replace('boot-frame', 'skipped'), good.replace('pq=21', 'pq=20'),
                    good + 'Unknown symbol', good + 'DRM_FAIL:line=19', good + 'X6833B-LAB-FAIL'):
            with self.assertRaises(ValueError):
                drm_guest.validate(bad, btf)

    def test_hrt_replay_requires_two_controls_and_matching_frames(self):
        btf = 'b' * 64
        good = btf + '  /sys/kernel/btf/x6833b_hrt_test\n'
        for src in (120, 90, 60):
            for dst, vfp in ((120, 54), (90, 899), (60, 2588)):
                good += f'DSI_MODES:{src}->{dst} flags={int(src != dst)} vfp={vfp}\n'
        index = 1
        for bits in (32, 64):
            good += ('gles invalid, disp:3, head:0, tail:0\ncheck_disp_info fail\n'
                     'layering_rule_start error:-14\n')
            for case, (n, mode) in enumerate(zip((1, 1, 1, 1, 3, 4, 5, 8, 12, 20, 3, 2),
                                                 (0, 0, 0, 0, 0, 2, 1, 0, 2, 2, 1, 0))):
                weight = (400, 400, 400, 400, 1200, 1600, 1200, 2400, 1200, 400, 1200, 800)[case]
                good += (f'HRT_PAIR:bits={bits} case={case} layers={n} mode={mode} indices={index},{index+1} '
                         f'weights={weight},{weight}\n')
                index += 2
            good += f'HRT_MATCH:bits={bits}\n'
        good += 'HRT_BLOBS:frames=48 verified=1\nHRT_UNLOADED\n'
        drm_guest.validate_replay(good, btf)
        for key, value in [('bits=64', 'bits=32'), ('case=3', 'case=0'), ('indices=5,6', 'indices=0,0'),
                           ('400,400', '400,0'), ('1200,1200', '400,400'), ('error:-14', 'error:-22'),
                           ('disp:3', 'disp:2'), ('frames=48', 'frames=47'), ('verified=1', 'verified=0'),
                           ('120->60', '120->90'), ('vfp=899', 'vfp=54'), ('flags=1', 'flags=0'),
                           ('layers=20', 'layers=19'), ('mode=2', 'mode=1'), ('2400,2400', '400,400'),
                           ('HRT_UNLOADED', ''), (btf, 'c' * 64), ('HRT_MATCH', 'Inv ovl:99\nHRT_MATCH')]:
            with self.subTest(key=key), self.assertRaises(ValueError):
                drm_guest.validate_replay(good.replace(key, value, 1), btf)

    def test_both_kms_clients_reproduce_the_pre_fix_atomic_error(self):
        btf = 'c' * 64
        good = btf + '  /sys/kernel/btf/x6833b_hrt_test\nKMS_STOP:buffers=0\nKMS_UNLOADED\n'
        for bits in (32, 64):
            good += f'KMS_BASELINE:bits={bits} linear=ok legacy_alpha=missing premult=EINVAL\n'
        drm_guest.validate_kms(good, btf, baseline=True)
        with self.assertRaises(ValueError):
            drm_guest.validate_kms(good, btf)
        for old, new in [('bits=32', 'bits=64'), ('EINVAL', 'ok'), ('buffers=0', 'buffers=1'),
                         ('KMS_UNLOADED', ''), (btf, 'b' * 64), ('linear=ok', 'linear=EINVAL')]:
            with self.subTest(old=old), self.assertRaises(ValueError):
                drm_guest.validate_kms(good.replace(old, new, 1), btf, baseline=True)

    def test_kms_requires_full_alpha_and_native_checks_for_both_abis(self):
        btf = 'e' * 64
        good = btf + '  /sys/kernel/btf/x6833b_hrt_test\nKMS_STOP:buffers=0\nKMS_UNLOADED\n'
        good += ('KMS_HRT:applied=24 released=24 errors=0\n'
                 'KMS_SYNC:presented=8 matrices=8 blanks=2 resumes=2\n'
                 'KMS_SYNC_STOP:sessions=1 timelines=34 pending=0 freed=4\n')
        for bits in (32, 64):
            good += (f'KMS_PANEL:bits={bits} modes=3 planes=15 caps=0x9047\n'
                     f'KMS_TIMELINE:bits={bits} inputs=8 presents=4 queued=1 sf=0 matrices=4 cycle=1\n')
        for bits in (32, 64):
            good += (f'KMS_PANEL:bits={bits} modes=3 planes=15 caps=0x9047\n'
                     f'KMS_REJECT:bits={bits} ranges=2 modifiers=5 protected=2\n'
                     f'KMS_MATRIX:bits={bits} invalid=4 rollback=4\n'
                     f'KMS_FADE:bits={bits} levels=256 readbacks=16 layers=2 retained=1\n'
                     f'KMS_REPEAT:bits={bits} range=32 test_only=1 fence=1 rollback=5 restored=1\n'
                     f'KMS_COLORS:bits={bits} formats=9 dim=1 native=1\n'
                     f'KMS_ROUTE:bits={bits} frames=8 afbc=4 ext=2 fences=24 modes=3\n')
        drm_guest.validate_kms(good, btf)
        for key in ('bits=32', 'bits=64', 'levels=256', 'modifiers=5', 'protected=2', 'ranges=2',
                    'modes=3', 'planes=15', 'caps=0x9047', 'applied=24', 'released=24', 'errors=0',
                    'inputs=8', 'presents=4', 'queued=1', 'sf=0', 'matrices=4', 'cycle=1', 'blanks=2',
                    'resumes=2', 'presented=8', 'matrices=8', 'sessions=1', 'timelines=34', 'pending=0', 'freed=4',
                    'frames=8', 'afbc=4', 'ext=2', 'fences=24', 'range=32', 'test_only=1',
                    'fence=1', 'rollback=5', 'restored=1',
                    'retained=1', 'readbacks=16', 'native=1', 'formats=9', 'dim=1', 'buffers=0', btf):
            with self.subTest(key=key), self.assertRaises(ValueError):
                drm_guest.validate_kms(good.replace(key, 'wrong', 1), btf)
        with self.assertRaises(ValueError):
            drm_guest.validate_kms(good, btf, baseline=True)
        for error in ('lyeblob lost ID', 'NULL comp error', 'wrong fbdc input', 'empty crtc state',
                      'import buf handle fail', 'Cannot get color matrix blob', 'create Fence Object failed'):
            with self.subTest(error=error), self.assertRaises(ValueError):
                drm_guest.validate_kms(good + error, btf)

    def test_android_drm_discovery_and_recovery(self):
        btf = 'f' * 64
        good = (btf + '  /sys/kernel/btf/x6833b_hrt_test\n' +
                libdrm_guest.LIBDRM + '  /system/lib64/libdrm.so\n'
                'LIBDRM_DISCOVERY:master=1 peer=0 caps=2,3,5 modes=120,90,60 crtc=23/23 SKIP_CONFIG=0 planes=15x19\n'
                'LIBDRM_MODESET:rgb332=8 pitch=1080 dim=4096x4096 session=16 um=69170x157560\n'
                'LIBDRM_PRIMARY:dim=3 rgba=2 retained=1 blank=1 resume=1 buffers=0\n'
                'KMS_SYNC_STOP:sessions=1 timelines=34 pending=0 freed=0\n'
                'KMS_SYNC:presented=0 matrices=0 blanks=1 resumes=1\n'
                'KMS_HRT:applied=0 released=0 errors=0\nKMS_STOP:buffers=0\nLIBDRM_UNLOADED\n')
        libdrm_guest.validate(good, btf)
        old = good.replace('23/23 SKIP_CONFIG=0', '22/23 missing=SKIP_CONFIG')
        libdrm_guest.validate(old, btf, baseline=True)
        with self.assertRaises(ValueError):
            libdrm_guest.validate(old, btf)
        with self.assertRaises(ValueError):
            libdrm_guest.validate(good, btf, baseline=True)
        for key in (btf, libdrm_guest.LIBDRM, 'master=1', 'peer=0', '120,90,60', 'SKIP_CONFIG', '15x19',
                    '4096x4096', 'session=16', '69170x157560', 'rgb332=8', 'retained=1', 'buffers=0',
                    'pending=0', 'timelines=34', 'resumes=1', 'errors=0', 'KMS_STOP', 'LIBDRM_UNLOADED'):
            with self.subTest(key=key), self.assertRaises(ValueError):
                libdrm_guest.validate(good.replace(key, 'wrong', 1), btf)
        for extra in (good, 'CANNOT LINK EXECUTABLE', 'Call trace:', 'Unknown symbol', 'LIBDRM_FAIL'):
            with self.assertRaises(ValueError):
                libdrm_guest.validate(good + extra, btf)

    def test_image_replaces_only_board_driver_and_its_checksum(self):
        key, sums = drm_image.MODULE, drm_image.SUMS
        old, new = b'original', b'new board driver'

        def entry(name, data):
            hdr = pair.REPACK['add_header'](name, 123)
            return hdr[:54] + f'{len(data):08x}'.encode() + hdr[62:], data

        row = (pair.sha(old) + '  /' + key + '\n').encode()
        keep = b'c' * 64 + b'  /lib/modules/other.ko\n'
        original = {key: entry(key, old), sums: entry(sums, row + keep), 'fox-stage': entry('fox-stage', b'keep')}
        with patch.object(drm_image, 'TEST9', pair.sha(old)):
            result = drm_image.update(original, new)
            self.assertEqual(list(result), list(original))
            self.assertEqual(result['fox-stage'], original['fox-stage'])
            self.assertEqual(original[key][1], old)
            self.assertEqual(result[key], entry(key, new))
            expected = (pair.sha(new) + '  /' + key + '\n').encode()
            self.assertEqual(result[sums], entry(sums, expected + keep))
            for invalid in (keep, row * 2, b'x' + row, row + keep.replace(b'other.ko', b'mediatek-drm.ko')):
                with self.assertRaises(ValueError):
                    drm_image.update(original | {sums: entry(sums, invalid)}, new)
            for invalid in (old, b''):
                with self.assertRaises(ValueError):
                    drm_image.update(original, invalid)
            with self.assertRaises(ValueError):
                drm_image.update(result, b'another build')
