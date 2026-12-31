# SPDX-License-Identifier: GPL-2.0-only
"""Require two complete Mali/PRIME exchanges with the correct SSPM policy."""
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

DLKM = Path(__file__).resolve().parent / 'dlkm'
with patch.object(sys, 'path', [str(DLKM)] + sys.path):
    import display_image
    import drm_guest
    from drm_lab import DRM, REPLAY
    import gpu_guest
    import module_abi
    import vendor_runtime


def transcript(valid):
    lines = ['JM_PASS:64 UK=11.46 G57r0p1 ctx=3 JS0=2']
    for bits, ctx in ((32, 4), (64, 5)):
        lines.extend([f'KMS_PANEL:bits={bits} modes=3 planes=15 caps=0x9047',
                      f'KMS_PRIME:bits={bits} UK=11.38 heaps=4 reexport=4 JS0=8 trigger=4 wait=4 ctx={ctx}',
                      f'KMS_TIMELINE:bits={bits} inputs=8 presents=4 queued=1 sf=0 matrices=4 cycle=1'])
        if valid:
            lines.append(f'DISPLAY-QOS:{bits}:{ctx}:13')
        lines.append(f'DISPLAY-CLEAN:{bits}')
    # HRT, present, transform, blank, resume, import, joint attachment, errors
    lines.append('DISPLAY-COUNTS:8 8 8 2 2 16 16 0')
    return '\n'.join(lines) + '\n'


class SharedDisplayTest(unittest.TestCase):
    def test_gralloc_requires_both_abis_and_the_composer(self):
        lines = []
        for bits, lib, digest in [(64, 'lib64', '35f6471015f52a99e1a6c149137afa816f5dd7cb98de6d6875394808647a20cf'),
                                  (32, 'lib', '47c0256841979a5e1ce9b0a9672bc4ca4132659a1c9d46dc7842066a847448ae')]:
            lines.append(f'{digest}  /vendor/{lib}/gralloc.common.so')
            lines.extend(f'GR_BUFFER:{bits} case={n} heap=mtk_mm-uncached stride=1088 ged=1' for n in range(4))
            lines.extend([f'GR_PRIME:{bits} fb=4 removed=4', f'GR_CLEAN:{bits}'])
        lines.extend(lines[1:5])
        lines.extend(['GR_CACHE:match=4 blend=4 mismatch=20 fb=4 removed=4',
                      'GR_AFBC:zero=2 explicit=2 hwc2460=2 header=167936',
                      'GR_FRAMES:hrt=6 afbc=6 linear=4 JS0=12 inputs=10 presents=6 waits=6',
                      'GR_COUNTS:14 14 8 4 3 26 26 0'])
        good = '\n'.join(lines) + '\n'
        gpu_guest.check_gralloc(good)
        for old, new in [('lib64/', 'lib/'), ('stride=1088', 'stride=1080'), ('ged=1', 'ged=0'),
                         ('GR_CLEAN:32', ''), ('case=1', 'case=3'), ('mismatch=20', 'mismatch=19'),
                         ('removed=4', 'removed=3'), ('26 26 0', '26 26 1'), ('26 26', '26 25'),
                         ('afbc=6', 'afbc=0'), ('JS0=12', 'JS0=7'), ('waits=6', 'waits=3'),
                         ('hwc2460=2', 'hwc2460=1'), ('inputs=10', 'inputs=8'), ('presents=6', 'presents=4'),
                         ('zero=2', 'zero=0'), ('header=167936', 'header=0'), ('14 14 8', '14 8 8')]:
            with self.assertRaises(ValueError):
                gpu_guest.check_gralloc(good.replace(old, new, 1))

    def test_system_graphics_namespace_keeps_both_unwinders(self):
        vr = vendor_runtime
        egl = {name: 'shared' for name in vr.SHARED}
        egl.update({'libbinder_ndk.so': 'binder', 'libunwindstack.so': 'vendor'})
        system = {'libbinder_ndk.so': 'binder', 'libunwindstack.so': 'system', 'libGLESv1_CM.so': 'GLES'}
        gr = {'libGLESv1_CM.so': 'GLES', 'gralloc.common.so': 'gralloc'}
        with patch.object(vr, 'closure', side_effect=lambda e, *_: {
                vr.EGL32: egl.copy(), vr.GR32: gr, vr.GL32: system}[e]):
            paths = vr.graphics_closure(vr.EGL32, None, None, None)
            self.assertEqual(paths['libunwindstack.so'], 'vendor')
            self.assertEqual(paths['system/libunwindstack.so'], 'system')
            self.assertNotIn('libGLESv1_CM.so', paths)
            self.assertEqual(paths['system/libGLESv1_CM.so'], 'GLES')
            gr['libc.so'] = 'different'
            with self.assertRaises(ValueError):
                vr.graphics_closure(vr.EGL32, None, None, None)

    def test_both_v753_egl_clients_must_complete(self):
        lines = []
        for bits, lib, digest in [(64, 'lib64', '281306ada226709f6f1fef70808479ec4e04939a0fefd4a9b6365f0a22bbbdf5'),
                                  (32, 'lib', 'cdb171d156b8c5cec47e060fbf7eb307c25dc5ff9fba17de325662ef5015cedc')]:
            lines.extend([f'{digest}  /vendor/{lib}/libGLES_mali.so', f'EGL_START:{bits}',
                          'EGL_INIT:1.4 vendor=ARM configs=25',
                          'EGL_GL:Mali-G57 MC4 OpenGL ES 3.2 v1.r32p1-01eac0.394145956bc7cd8e697b330aba11e3d3',
                          'EGL_END:shaders=2 draws=2 swaps=2'])
        good = '\n'.join(lines) + '\n'
        gpu_guest.check_egl(good)
        for bad in (good.replace('lib64/', 'lib/'), good.replace('START:32', 'START:64'),
                    good.replace('G57', 'G52'), good.replace('swaps=2', 'swaps=0', 1),
                    good.replace('configs=25', 'configs=0'), good + 'Fatal signal 6'):
            with self.assertRaises(ValueError):
                gpu_guest.check_egl(bad)

    def test_only_the_verified_guest_can_substitute_for_the_drm_provider(self):
        with tempfile.TemporaryDirectory() as name:
            stage = Path(name)
            early = stage / 'vendor_boot/lib/modules'
            early.mkdir(parents=True)
            panel = early / 'panel-x6833b.ko'
            panel.write_bytes(b'panel')
            production = early / DRM
            production.write_bytes(b'drm')
            hashes = {str(p.relative_to(stage)): gpu_guest.digest(p) for p in (production, panel)}
            manifest = dict(vendor_boot_sha256=display_image.TEST15, sha256=hashes)
            (stage / 'stages.json').write_text(json.dumps(manifest))
            (stage / 'vmlinux.symvers').write_text('0x81dc4d9e module_layout vmlinux EXPORT_SYMBOL\n')
            virtual = {'split_btf': {REPLAY: 'virtual-btf'}}
            consumers = ('ccci_md_all.ko', 'thermal_interface.ko', 'ged.ko')
            files = {'lib/modules/' + n: early / n for n in (DRM, *consumers)}
            paths = files.copy()
            btf = {}
            module = gpu_guest.REPORT['Module']
            mods = {n: module(early / n, '6.12', ('mediatek_drm',)) for n in consumers}
            mods[REPLAY] = module(stage / REPLAY, '6.12', ())

            def versions(p):
                return ({}, {'display': 7}) if p.name == REPLAY else ({'display': 7}, {})

            def attach():
                return gpu_guest.attach_display(stage, stage, stage, paths, btf, stage, stage)

            with patch.dict(display_image.ATOMIC, {DRM: gpu_guest.digest(production)}), \
                    patch.object(drm_guest, 'check_builds', return_value=virtual), \
                    patch.object(drm_guest, 'code', return_value=b'code') as code, \
                    patch.object(drm_guest, 'mode_bytes', return_value=b'timing') as timing, \
                    patch.object(gpu_guest, 'module_export_records', return_value={'display': 7}) as exports, \
                    patch.dict(gpu_guest.REPORT, read_module=lambda p: mods[p.name]), \
                    patch.object(gpu_guest, 'check_versions', side_effect=lambda m, v:
                                 module_abi.check_versions(m, v, versions)):
                result, count = attach()
                self.assertEqual(count, 3)
                self.assertEqual(list(result.values()), [stage / REPLAY, *(early / n for n in consumers)])
                self.assertEqual(paths, files)
                self.assertEqual(btf, virtual['split_btf'])
                self.assertEqual(mods['ged.ko'].depends, ('mediatek_drm',))
                with self.assertRaisesRegex(ValueError, 'single staged'):
                    attach()
                btf.clear()
                for wrong in (display_image.TEST14, display_image.TEST17, display_image.TEST19, 'unknown'):
                    (stage / 'stages.json').write_text(json.dumps(manifest | {'vendor_boot_sha256': wrong}))
                    with self.assertRaisesRegex(ValueError, 'TEST15/17/19 DRM'):
                        attach()
                (stage / 'stages.json').write_text(json.dumps(manifest))
                for field in (code, timing, exports):
                    field.side_effect = [field.return_value, None]
                    with self.assertRaisesRegex(ValueError, 'TEST15/17/19 DRM'):
                        attach()
                    field.side_effect = None
                for path in (production, panel):
                    data = path.read_bytes()
                    path.write_bytes(b'other build')
                    with self.assertRaisesRegex(ValueError, 'TEST15/17/19 DRM'):
                        attach()
                    path.write_bytes(data)
                for paths in (files | {'lib/modules/' + REPLAY: stage / REPLAY},
                              files | {'lib/modules/' + DRM: stage / DRM},
                              files | {'other': production}, {}):
                    with self.assertRaisesRegex(ValueError, 'single staged'):
                        attach()
                paths = dict(reversed(files.items()))
                with self.assertRaisesRegex(ValueError, 'no preceding provider'):
                    attach()
                paths = files.copy()
                del paths['lib/modules/ged.ko']
                with self.assertRaisesRegex(ValueError, 'unexpected DRM consumer'):
                    attach()
                self.assertEqual(btf, {})

    def test_qos_only_when_the_window_is_available(self):
        for valid in (False, True):
            good = transcript(valid)
            gpu_guest.check_display(good, valid)
            with self.assertRaises(ValueError):
                gpu_guest.check_display(good, not valid)
        for bad in ('DISPLAY-QOS:32:5:13', 'DISPLAY-QOS:32:4:6', 'DISPLAY-QOS:64:4:13', ''):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                gpu_guest.check_display(transcript(True).replace('DISPLAY-QOS:32:4:13', bad), True)

    def test_every_use_must_share_the_gem_buffer_and_fence(self):
        for valid in (False, True):
            good = transcript(valid)
            for old, new in [('bits=32', 'bits=64'), ('planes=15', 'planes=2'), ('heaps=4', 'heaps=3'),
                             ('reexport=4', 'reexport=0'), ('trigger=4', 'trigger=3'), ('wait=4', 'wait=0'),
                             ('JS0=8', 'JS0=4'), ('inputs=8', 'inputs=0'), ('cycle=1', 'cycle=0'),
                             ('16 16 0', '16 15 0'), ('16 16 0', '16 16 1'), ('8 8 8', '7 8 8'),
                             ('DISPLAY-CLEAN:32', ''), ('DISPLAY-CLEAN:64', 'DISPLAY-CLEAN:32'),
                             ('ctx=5', 'ctx=4'), ('ctx=4', 'ctx=3')]:
                with self.subTest(old=old, new=new, valid=valid), self.assertRaises(ValueError):
                    gpu_guest.check_display(good.replace(old, new, 1), valid)
            for extra in (good, 'DRM_FAIL:bits=64', 'import buf handle fail', 'create Fence Object failed',
                          'empty crtc state', 'lyeblob lost ID', 'Cannot get color matrix blob'):
                with self.assertRaises(ValueError):
                    gpu_guest.check_display(good + extra, valid)
            lines = good.splitlines()
            for i in range(1, len(lines)):
                with self.subTest(line=i), self.assertRaises(ValueError):
                    gpu_guest.check_display('\n'.join(lines[:i] + lines[i + 1:]), valid)
                if i > 1:
                    bad = lines.copy()
                    bad[i - 1], bad[i] = bad[i], bad[i - 1]
                    with self.assertRaises(ValueError):
                        gpu_guest.check_display('\n'.join(bad), valid)
