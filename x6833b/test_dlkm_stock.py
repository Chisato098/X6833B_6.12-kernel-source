# SPDX-License-Identifier: GPL-2.0-only
"""Production stages must stay separate from the QEMU modules."""
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

DLKM = Path(__file__).resolve().parent / 'dlkm'
with patch.object(sys, 'path', [str(DLKM)] + sys.path):
    import baseline
    import build
    import display_image
    import gpu_lab
    import load
    import pair
    import ports
    import ports_guest
    import stock_guest
    import stock_stage as stock


class StockStageTest(unittest.TestCase):
    def test_test20_requires_its_own_manifest_and_relay_display(self):
        stages = stock_guest.VIDEO_STAGES
        new, old = stock_guest.fox_report.TEST20, stock_guest.fox_report.VIDEO_DLKM
        self.assertNotEqual(stages[display_image.TEST19, new], stages[display_image.TEST19, old])
        self.assertEqual({first for first, late in stages if late == new}, {display_image.TEST19, display_image.TEST21})
        self.assertEqual(len(stages), len(set(stages.values())))

    def test_insmod_results_are_buffered_in_order_and_checked_against_live_modules(self):
        groups = dict(vendor_boot=['aee_hangdet.ko'], vendor_dlkm=['late-driver.ko', 'failed.ko'])
        with tempfile.TemporaryDirectory() as tmp:
            script = load.HEADER + '''
insmod() {
    echo "[  69.328605][ T263] deferred probe"
    test "$1" != /late/failed.ko
}
load_module /lib/modules/aee_hangdet.ko
load_module /late/late-driver.ko
load_module /late/failed.ko
''' + load.FOOTER.split('for a in', 1)[0]
            output = subprocess.check_output(['sh', '-c', script.replace('/tmp/attempts', 'attempts')],
                                             cwd=tmp, text=True)
        self.assertEqual(output.splitlines()[:3], ['[  69.328605][ T263] deferred probe'] * 3)
        text = output + ('MODULES-BEGIN\nlate_driver 4096 0 - Live 0x0\naee_hangdet 4096 0 - Live 0x0\n'
                         'virt_fmeter 4096 0 - Live 0x0\nMODULES-END\n')
        expected = {'vendor_boot': dict(attempted=1, loaded=1, failures=[]),
                    'vendor_dlkm': dict(attempted=2, loaded=1, failures=['failed.ko'])}
        self.assertEqual(load.analyze(text, groups, ['virt_fmeter']), expected)
        for before, after in [('START:failed.ko\n', ''), ('START:failed.ko', 'START:late-driver.ko'),
                              ('PASS:aee_hangdet.ko', 'PASS:aee_hangdet.ko[ T263] deferred probe'),
                              ('FAIL:failed.ko', 'PASS:failed.ko'), ('PASS:late-driver.ko', 'FAIL:late-driver.ko'),
                              ('virt_fmeter ', 'other '), ('deferred probe', 'invalid module format')]:
            with self.subTest(after=after), self.assertRaises(ValueError):
                load.analyze(text.replace(before, after), groups, ['virt_fmeter'])

    def test_android_resolvers_use_the_expected_lists_before_late_mount(self):
        manifest = dict(insmod=['late.ko'], optional=['other.ko'], stock_aliases={}, split_btf={})
        for resolver, name in [('toolbox', 'modules.load.recovery'), ('toolbox_ramdisk', 'modules.load')]:
            script = stock_guest.actions(manifest, resolver)
            steps = [f'ln -sf {resolver} /system/bin/modprobe\nearly_list={name}\n',
                     'modprobe -d . --all="$early_list"', 'snapshot vendor_boot', 'mount -t erofs',
                     'done\nln -sf ' + resolver + ' /system/bin/modprobe', 'insmod /virt-fmeter.ko',
                     'modprobe -a -d /vendor/lib/modules $(cat /vendor/lib/modules/modules.load)',
                     'wait "$peer"', 'snapshot vendor_dlkm',
                     'insmod /vendor/lib/modules/late.ko', 'snapshot insmod', 'modprobe -d . other.ko',
                     'sha256sum -c /identities', 'echo MODULES-BEGIN']
            offsets = [script.index(s) for s in steps]
            self.assertEqual(offsets, sorted(offsets))
            self.assertNotIn('insmod /vendor/lib/modules/scp.ko', script)

    def test_bt_negative_control_is_separate_from_the_normal_boot(self):
        manifest = dict(insmod=['wmt_drv.ko', 'bt_drv_connac1x.ko'], optional=[], stock_aliases={}, split_btf={})
        normal = stock_guest.actions(manifest, 'toolbox')
        self.assertNotIn('READY-NO', normal)
        probe = stock_guest.actions(manifest, 'toolbox', radio=True)
        self.assertLess(probe.index('READY-NO:'), probe.index('modprobe -a -d'))
        self.assertLess(probe.index('insmod /vendor/lib/modules/wmt_drv.ko'), probe.index('READY-YES:'))
        self.assertEqual(stock_guest.split_count(manifest), 37)
        manifest['split_btf'][gpu_lab.SSPM + '.ko'] = 'hash'
        with self.assertRaisesRegex(ValueError, 'incomplete GPU'):
            stock_guest.split_count(manifest)
        manifest['split_btf'][gpu_lab.MALI + '.ko'] = 'hash'
        self.assertEqual(stock_guest.split_count(manifest), 39)
        for name in ('mtk-vcu.ko', 'mtk-vcodec-enc.ko'):
            manifest['split_btf'][name] = 'hash'
            with self.assertRaisesRegex(ValueError, 'incomplete VCU'):
                stock_guest.split_count(manifest)
        manifest['split_btf']['mtk-vcodec-dec.ko'] = 'hash'
        self.assertEqual(stock_guest.split_count(manifest), 41)
        manifest['split_btf']['mt6358_battery.ko'] = 'hash'
        with self.assertRaisesRegex(ValueError, 'incomplete supply'):
            stock_guest.split_count(manifest)
        manifest['split_btf']['mtk_battery_manager.ko'] = 'hash'
        self.assertEqual(stock_guest.split_count(manifest), 43)
        self.assertEqual(display_image.merged_hash(display_image.TEST23),
                         display_image.merged_hash(display_image.TEST22))
        self.assertEqual([late for first, late in stock_guest.VIDEO_STAGES if first == display_image.TEST23],
                         [stock_guest.FULL])
        for name in stock.GPU.values():
            del manifest['split_btf'][name + '.ko']
        with self.assertRaisesRegex(ValueError, 'incomplete VCU'):
            stock_guest.split_count(manifest)

    def test_video_builds_cannot_stage_guest_or_control(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)
            for key in ('vcu', 'codec'):
                for mode in ('guest', 'guest-base', 'base'):
                    (path / 'build.json').write_text(json.dumps({key: mode}))
                    with self.assertRaisesRegex(ValueError, 'only production video'):
                        stock.production(path, path, key, 'hash', 'release')

    def test_each_live_snapshot_has_the_exact_production_order(self):
        manifest = dict(vendor_boot=['leds-mtk.ko', 'mediatek-drm.ko'], vendor_dlkm=['scp.ko', 'audio_ipi.ko'],
                        insmod=['dev_gc.ko'], optional=['read_ahead.ko'])
        names, lines = [], []
        for phase in stock.GROUPS:
            if phase == 'vendor_dlkm':
                names.append('virt_fmeter')
            names.extend(stock.norm(n) for n in manifest[phase])
            if phase == 'optional':
                lines.append('MODULES-BEGIN')
                lines.extend(f'{n} 4096 0 - Live 0x0' for n in reversed(names))
                lines.append('MODULES-END')
            else:
                lines.extend(f'LIVE:{phase}:{n}' for n in reversed(names))
        text = '\n'.join(lines) + '\n'
        stock_guest.check_stages(text, manifest)
        pulse = ('[  153.077429][   T83] mtk_disp_pwm_apply rate[3dfd240] clk_div[0] div[3b9aca00] '
                 'high_width[255] value[16714239] period[2559]\n')
        interleaved = text.replace('LIVE:insmod:scp', 'LIVE:insmod:s' + pulse + 'cp')
        stock_guest.check_stages(interleaved, manifest)
        with self.assertRaisesRegex(ValueError, 'modules after insmod'):
            stock_guest.check_stages(interleaved.replace('period[2559]', 'invalid'), manifest)
        for phase in stock.GROUPS:
            prefix = f'LIVE:{phase}:' if phase != 'optional' else ''
            i = next(i for i, s in enumerate(lines) if s.startswith(prefix + 'mediatek_drm'))
            bad = lines.copy()
            bad[i], bad[i + 1] = bad[i + 1], bad[i]
            with self.assertRaisesRegex(ValueError, 'order after ' + phase):
                stock_guest.check_stages('\n'.join(bad), manifest)
        for old, new in [(' Live ', ' Coming '), ('LIVE:insmod:scp', 'LIVE:insmod:audio_ipi'),
                         ('LIVE:vendor_dlkm:virt_fmeter\n', ''), ('MODULES-END', 'broken')]:
            with self.assertRaises(ValueError):
                stock_guest.check_stages(text.replace(old, new), manifest)

    def test_only_matching_report_pairs_can_seed_a_build(self):
        with tempfile.TemporaryDirectory() as name:
            root = Path(name)
            stages, candidates = (root / n for n in baseline.REPORTS)
            original, imported = (b'[1]', b'[2]'), (b'[3]', b'[4]')
            with patch.object(baseline, 'ORIGINAL', tuple(map(pair.sha, original))), \
                    patch.object(baseline, 'IMPORTED', tuple(map(pair.sha, imported))):
                for s, c in (original, imported):
                    stages.write_bytes(s)
                    candidates.write_bytes(c)
                    self.assertEqual(baseline.checked(root), (json.loads(s), json.loads(c)))
                for c in (original[1], imported[1] + b'\n'):
                    candidates.write_bytes(c)
                    with self.assertRaisesRegex(ValueError, 'TEST2 reports'):
                        baseline.checked(root)

    def test_only_five_previously_missing_names_and_two_builtins(self):
        source = baseline.mapping(stock.BUILTIN)
        self.assertEqual([len(source['vendor_dlkm.' + k]) for k in ('load', 'insmod', 'optional')], [178, 12, 14])
        missing = {n for group in source.values() for n, v in group.items() if v == 'unresolved'}
        self.assertEqual(missing, {'fpsgo.ko', 'pnpmgr.ko', 'tran_fre.ko', 'dev_gc.ko', 'defrag_gc_ko.ko'})
        rows, unique = stock.stock_map({'stock': source}, stock.BUILTIN)
        self.assertEqual(len(unique), 202)
        self.assertTrue(all(unique[n] == n for n in missing))
        self.assertEqual(unique['gpueb.ko'], 'mtk_gpueb.ko')
        self.assertEqual(unique['mtk_fpsgo.ko'], 'mtk_fpsgo_v3.ko')
        self.assertEqual(rows['vendor_dlkm.load'].keys() & rows['vendor_dlkm.insmod'].keys(),
                         {'fpsgo.ko', 'tran_fre.ko'})
        with self.assertRaisesRegex(ValueError, 'missing built-in'):
            stock.stock_map({'stock': source}, {'lzo.ko'})
        source['vendor_dlkm.insmod']['dev_gc.ko'] = 'defrag_gc_ko.ko'
        with self.assertRaisesRegex(ValueError, 'exact filename'):
            stock.stock_map({'stock': source}, stock.BUILTIN)

    def test_aliases_never_shadow_existing_modules_or_cross_stages(self):
        names = {'x-y.ko': 'new-name.ko', 'x.ko': 'early.ko', 'lzo.ko': 'built-in', 'same.ko': 'same.ko'}
        late = ['new-name.ko', 'same.ko']
        keys = {'new_name', 'same', 'early'}
        self.assertEqual(stock.stock_aliases(names, late, keys),
                         dict.fromkeys(['x-y', 'x_y', 'x-y.ko', 'x_y.ko'], 'new_name'))
        with self.assertRaisesRegex(ValueError, 'shadow'):
            stock.stock_aliases(names, late, keys | {'x_y'})
        with self.assertRaisesRegex(ValueError, 'ambiguous'):
            stock.stock_aliases(names | {'x_y.ko': 'same.ko'}, late, keys)

    def test_display_pair_rejects_stale_missing_or_redirected_led(self):
        with tempfile.TemporaryDirectory() as name:
            root = Path(name)
            drm, led = root / display_image.DRM, root / display_image.LED
            drm.write_bytes(b'drm')
            paths = {p.name: p for p in (drm, led)}
            pins = {drm.name: pair.sha(b'drm'), led.name: pair.sha(b'led')}
            with patch.object(ports_guest, 'RELEASES', {'test': pins}):
                for contents in (None, b'old'):
                    if contents:
                        led.write_bytes(contents)
                    with self.assertRaisesRegex(ValueError, 'both display'):
                        ports_guest.display_providers(drm)
                led.write_bytes(b'led')
                self.assertEqual(ports_guest.display_providers(drm), paths)
                with self.assertRaisesRegex(ValueError, 'both display'):
                    ports_guest.display_providers(led)
                moved = led.rename(root / 'different.ko')
                led.symlink_to(moved)
                with self.assertRaisesRegex(ValueError, 'both display'):
                    ports_guest.display_providers(drm)

    def test_staging_recomputes_sources_and_provider_set(self):
        for mode in ('board', 'gc', 'perf', 'mali', 'sspm'):
            with self.subTest(mode=mode), tempfile.TemporaryDirectory() as name:
                root = Path(name)
                if mode == 'board':
                    files = {n: DLKM / n for n in build.LOCAL_INPUTS}
                    files.update(build.board_sources(DLKM.parent.parent))
                    providers = ['transsion_tranlog', *build.BOARD_PROVIDERS]
                elif mode in stock.GPU:
                    files, providers, _ = gpu_lab.prepare(DLKM.parent.parent, root, mode)
                else:
                    files, providers, _ = ports.prepare(DLKM.parent.parent, root, mode)
                for key, path in files.items():
                    (root / key).parent.mkdir(exist_ok=True, parents=True)
                    shutil.copyfile(path, root / key)
                data = {'sources': {k: build.digest(p) for k, p in files.items()},
                        'providers': dict.fromkeys(providers)}
                stock.check_sources(data, root, mode)
                with self.assertRaisesRegex(ValueError, 'provider set'):
                    stock.check_sources(data | {'providers': {}}, root, mode)
                with self.assertRaisesRegex(ValueError, 'stale sources'):
                    stock.check_sources(data | {'sources': data['sources'] | {'virt-rv.c': 'fake'}}, root, mode)
                changed = 'ddk.mk' if mode in ('perf', 'mali') else 'Kbuild'
                (root / changed).write_bytes(b'changed')
                with self.assertRaisesRegex(ValueError, 'build rules|stale sources'):
                    stock.check_sources(data, root, mode)

    def test_gpu_builds_require_production_mode(self):
        with tempfile.TemporaryDirectory() as name:
            root = Path(name)
            for mode in stock.GPU:
                for other in ('model', 'model-base', 'peer', 'mali-base', 'sspm-base'):
                    (root / 'build.json').write_text(json.dumps({'gpu': other}))
                    with self.assertRaisesRegex(ValueError, 'unexpected .* build'):
                        stock.production(root, root, mode, '', '')

    def test_missing_speaker_reference_still_requires_the_entire_abi(self):
        obj = SimpleNamespace(aliases=['of:speaker'], depends=('scp', 'audio_ipi'), vermagic='6.12')
        abi = {'exports': {'out': [1, 'EXPORT_SYMBOL_GPL', '']}, 'imports': {'in': 2},
               'aliases': obj.aliases, 'depends': sorted(obj.depends), 'vermagic': obj.vermagic}
        with patch.object(ports, 'SPEAKER_ABI', pair.sha(json.dumps(abi, sort_keys=True).encode())):
            check = ports.speaker_contract(obj, abi['exports'], abi['imports'])
            self.assertEqual(check['transports'], ['audio_ipi', 'scp'])
            for exports, imports in (({}, abi['imports']), (abi['exports'], {'in': 3})):
                with self.assertRaisesRegex(ValueError, 'PCM provider contract'):
                    ports.speaker_contract(obj, exports, imports)
            obj.depends = ('scp',)
            with self.assertRaisesRegex(ValueError, 'PCM provider contract'):
                ports.speaker_contract(obj, abi['exports'], abi['imports'])

    def test_fixtures_and_unexpected_duplicate_providers_cannot_enter_the_bundle(self):
        with tempfile.TemporaryDirectory() as name:
            root = Path(name)
            modules = root / 'bundle/modules'
            modules.mkdir(parents=True)
            meta = dict(image=pair.IMAGE_SHA, base_btf='btf', symvers=pair.SYM_SHA)
            build_data = dict(image=pair.IMAGE_SHA, base_btf='btf', kernel_symvers=pair.SYM_SHA)
            (modules / 'scp.ko').write_bytes(b'old')
            meta['modules'] = {'scp.ko': pair.sha(b'old')}
            (root / 'pair.json').write_text(json.dumps(meta))
            for obj in ('virt-rv.ko', 'fps_test.ko', 'scp.ko'):
                (root / 'build.json').write_text(json.dumps(build_data | {'modules': {obj: pair.sha(b'new')}}))
                with self.assertRaisesRegex(ValueError, 'base board|duplicate local provider'):
                    pair.extend(root, root, root / 'out')
                self.assertFalse((root / 'out').exists())
                self.assertEqual((modules / 'scp.ko').read_bytes(), b'old')
