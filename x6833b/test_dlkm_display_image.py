# SPDX-License-Identifier: GPL-2.0-only
"""TEST13 display providers, TEST14 DT header and read-only recovery report."""
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

DLKM = Path(__file__).resolve().parent / 'dlkm'
with patch.object(sys, 'path', [str(DLKM)] + sys.path):
    import board_dt
    import display_image as display
    import fox_guest
    import fox_report
    import mmqos_guest
    import pair


class DisplayImageTest(unittest.TestCase):
    def test_mmqos_control_must_reproduce_each_phone_port_once(self):
        self.assertEqual(display.RELEASES[display.TEST21], display.RELEASES[display.TEST19])
        self.assertEqual(display.merged_hash(display.TEST21), board_dt.ICC_MERGED)
        self.assertNotEqual(board_dt.ICC_MERGED, board_dt.RELAY_MERGED)
        self.assertEqual(sum(n for _, n in mmqos_guest.PORTS.values()), 59)
        control = ''.join(f'OF: {node}: could not find phandle {port}\n'
                          for node, (port, _) in mmqos_guest.PORTS.items())
        mmqos_guest.validate(control, True)
        mmqos_guest.validate('', False)
        for bad in (control + control, control.replace('262146', '1234'), '', control.split('\n', 1)[1]):
            with self.assertRaises(ValueError):
                mmqos_guest.validate(bad, True)
        with self.assertRaises(ValueError):
            mmqos_guest.validate(control, False)

    def test_relay_is_bound_to_the_active_display_and_exact_release(self):
        self.assertEqual(display.RELEASES[display.TEST19], display.RELEASES[display.TEST17])
        self.assertEqual(display.merged_hash(display.TEST19), board_dt.RELAY_MERGED)
        self.assertEqual(display.merged_hash(display.TEST17), board_dt.MERGED)
        self.assertNotEqual(board_dt.RELAY_MERGED, board_dt.MERGED)
        with self.assertRaises(ValueError):
            display.merged_hash('unknown')
        names = [f'opt{i}' for i in range(50)]
        names[14] = board_dt.USE_PQ
        good = [' '.join(names), '0 ' * 50, 'okay', 'mediatek,mt6789-disp', 'disabled',
                '/v908-legacy/legacy-dispsys_config']
        with patch.object(subprocess, 'check_output', side_effect=good) as read:
            self.assertEqual(board_dt.display_values('test', False), ['0'] * 50)
            for call in read.call_args_list[:4]:
                self.assertEqual(call.args[0][-2], board_dt.DISPLAY)
        for index, bad in enumerate([good[0].replace(board_dt.USE_PQ, 'opt1'), '0 ' * 47, 'disabled',
                                     'other', 'okay', board_dt.DISPLAY]):
            values = good.copy()
            values[index] = bad
            with patch.object(subprocess, 'check_output', side_effect=values), self.assertRaises(ValueError):
                board_dt.display_values('test', False)
        with patch.object(subprocess, 'check_output', side_effect=good), self.assertRaises(ValueError):
            board_dt.display_values('test', True)

    @staticmethod
    def report():
        ids = {display.DRM: {'note_sha256': '0377a82184d06f646d8994eda8a4e172066fc680994a3118ec1c490a154d4d47'},
               display.LED: {'note_sha256': '61c75b46c30e4e80fd53e678b448f5964ece33e03ca31805048b04e50dd6b494'}}
        return display.diagnostic((DLKM / 'cek11').read_bytes(), ids)

    def test_boot_source_requires_evidence_and_does_not_print_pstore(self):
        program = fox_report.update(self.report()).decode().split('awk -v src="${f##*/}" \'', 1)[1].split("'", 1)[0]
        recovery = 'avc: denied scontext=u:r:recovery:s0 tcontext=u:object_r:bootanim_system_prop:s0'
        android = "init: starting service 'surfaceflinger'..."
        charger = 'mtk_rtc_probe, bootmode:8'
        for text, label in [(recovery, 'OrangeFox'), (android, 'Android'), (charger, 'KPOC'),
                            ('bootmode:80', '?'), ('init: Parsing file /vendor/etc/init/init.stucklogo.rc...', '?'),
                            ('boot_progress_enable_screen', 'Android'), (charger + '\n' + android, 'campuran'),
                            (android + '\n' + recovery, 'campuran'), ('[SSPM] Reserved Memory Failed', '?')]:
            with self.subTest(text=text):
                report = subprocess.check_output(['awk', '-v', 'src=test', program], text=True,
                                                 input=text + '\nPRIVATE-MESSAGE\n')
                self.assertIn('Asal=' + label + ' ', report)
                self.assertNotIn('PRIVATE-MESSAGE', report)
        records = '''bootmode:8
kbase_platform_device_probe [end] err = -1
[SSPM] Reserved Memory Failed
GPU BM init failed (JM)
bt_drv_connac1x: Unknown symbol example (err -2)
DRM atomic commit failed: fence timed out
mtk_disp_pwm_apply rate[3dfd240] clk_div[0] div[3b9aca00] high_width[0] value[2559] period[2559]
mtk_disp_pwm_apply rate[3dfd240] clk_div[0] div[3b9aca00] high_width[42] value[42] period[2559]
'''
        report = subprocess.check_output(['awk', '-v', 'src=test', program], text=True, input=records)
        for line in ['Asal=KPOC LED-log=? modul-err=1 fence=1 stuck=0', 'BT-simbol=1',
                     'Mali ok/gagal=0/1 BM=1 SSPM LK/gagal=0/1', 'PWM-log=1 nol=1 akhir=0/2560',
                     'CRTC on/off=0/0 KMS-err=1 GPU-err=0']:
            self.assertIn(line, report.splitlines())

    def test_report_limits_address_output_and_reuses_the_known_mapping_guard(self):
        original = self.report()
        text = fox_report.update(original).decode()
        with self.assertRaises(ValueError):
            fox_report.update(original + b' ')
        for k in ['@MAPPING@', '@DLKM@', 'insmod ', 'mount ', 'setprop ', 'curl ', 'wget ', 'dd ',
                  'vendor_dlkm_sha256=', 'echo "$dlkm"', 'echo "$bytes"']:
            self.assertNotIn(k, text)

    def test_atomic_scanout_samples_are_counts_only(self):
        ids = {display.DRM: {'note_sha256': '0b2eb2c0c0c65080e31d5896ea4e5ceba2f46494ec1092c01240d59770d17ebd'},
               display.LED: {'note_sha256': '61c75b46c30e4e80fd53e678b448f5964ece33e03ca31805048b04e50dd6b494'}}
        base = display.diagnostic((DLKM / 'cek11').read_bytes(), ids)
        with self.assertRaises(ValueError):
            fox_report.update(base)
        with self.assertRaises(ValueError):
            fox_report.update(self.report(), atomic=True)
        script = fox_report.update(base, atomic=True).decode()
        self.assertIn('drm=TEST15', script)
        program = script.split('awk -v src="${f##*/}" \'', 1)[1].split("'", 1)[0]
        rows = '''[DISP] X6833B OVL: eof=4000 size=1080x2460 alpha=255 aen=1 afbc=1 dim=0
[DISP] X6833B OVL: eof=4000 size=1080x2460 alpha=0 aen=0 afbc=0 dim=0
[DISP] X6833B OVL: eof=4090 size=1080x2460 alpha=0 aen=1 afbc=0 dim=1
[DISP] X6833B OVL: eof=1234 size=PRIVATE
vcu ipi 1 ack time out !0
init: starting service 'bootanim'...
init: Service 'v3avpud' (pid 345) received signal 9
'''
        report = subprocess.check_output(['awk', '-v', 'src=test', program], text=True, input=rows)
        self.assertIn('OVL=3 EOF-naik=1 alfa0=1 AFBC=1 dim=1', report.splitlines())
        self.assertIn('anim-start=1 VCU-timeout=1 vpud-kill=1', report.splitlines())
        self.assertNotRegex(report, 'PRIVATE|4090|4000|345|1080')

    def test_afbc_report_distinguishes_missing_and_explicit_rows(self):
        ids = {display.DRM: {'note_sha256': 'aef0c3ffbb5c7a2006866bee7545e02780d987a3772459911ee3d87cc0ebcd78'},
               display.LED: {'note_sha256': '61c75b46c30e4e80fd53e678b448f5964ece33e03ca31805048b04e50dd6b494'}}
        base = display.diagnostic((DLKM / 'cek11').read_bytes(), ids)
        for atomic, afbc in [(False, False), (True, False), (False, True)]:
            with self.assertRaises(ValueError):
                fox_report.update(base, atomic, afbc)
        script = fox_report.update(base, True, True).decode()
        self.assertIn('drm=TEST17', script)
        self.assertIn(fox_report.VIDEO_DLKM + ') match=TEST16', script)
        self.assertIn(fox_report.DLKM + ') match=TEST14', script)
        program = script.split('awk -v src="${f##*/}" \'', 1)[1].split("'", 1)[0]
        line = ('[DISP] X6833B OVL: eof=2123 size=1080x2460 alpha=255 aen=0 afbc=1 dim=0 '
                'pitch=4352 rows={} rgba=1 ovl2l=1')
        data = '\n'.join(line.format(n) for n in ['0/0', '0/2464', '2460/2460', '2464/2464', 'PRIVATE'])
        data += '''
init: Service 'bootanim' (pid 1234) received signal 9 oneshot service took 19.8 seconds in background
init: processing action (sys.boot_completed=1) from (/system/etc/init/hw/init.rc:900)
vcodec_vcu_send_msg() send fail vcu_id=1 msg_id=A100 status=-5
'''
        report = subprocess.check_output(['awk', '-v', 'src=test', program], text=True, input=data)
        self.assertIn('OVL=4 EOF-naik=0 alfa0=0 AFBC=4 dim=0', report.splitlines())
        self.assertIn('VPITCH nol/pulih/valid=2/1/2', report.splitlines())
        self.assertIn('anim-akhir=1 boot-selesai=1 A100=1', report.splitlines())
        self.assertNotRegex(report, 'PRIVATE|2123|1234|2464|4352')

    def test_mapping_and_lk_cell_shape(self):
        text = fox_report.update(self.report()).decode()
        self.assertEqual(text.count('mapping vendor_dlkm_a'), 2)
        self.assertEqual(text.count(fox_report.DLKM), 1)
        self.assertIn('[ "$sectors" = 73920 ]', text)
        cell = text[text.index('cell() {'):text.index('echo "LK saat ini:')]
        with tempfile.TemporaryDirectory() as tmp:
            cell = cell.replace('/sys/firmware/devicetree/base/sspm@10400000', tmp)
            for raw, label in [(b'', '?'), (bytes(3), '?'), (bytes(4), '0'),
                               (b'\x71\x07\0\0', '1'), (b'\0\0\0\1', '1'), (bytes(5), '?')]:
                (Path(tmp) / 'test').write_bytes(raw)
                self.assertEqual(subprocess.check_output(['sh', '-c', cell + 'cell test'], text=True), label + '\n')

    def test_mapping_guest_requires_all_six_refusals_in_order(self):
        good = 'FOX-OLD:dual-rejected\nFOX-CHECKS:30\nMAPPING-OK\n'
        good += ''.join(f'MAPPING-REFUSED:{n}\n' for n in range(1, 7)) + 'MAPPING-REFUSALS:6\n'
        good += ('vendor_dlkm_a=?\nTEST14 / OrangeFox / slot a\nFOX: tahap=? siap=? stop=-\n'
                 'Asal=Android LED-log=? modul-err=0 fence=0 stuck=0\n') * 2
        fox_guest.validate_reports(good)
        for bad in [good + 'PRIVATE-MESSAGE', good.replace('MAPPING-REFUSED:3', 'MAPPING-REFUSED:2'),
                    good.replace('MAPPING-OK', ''), good.replace('FOX-CHECKS:30', 'FOX-CHECKS:29'),
                    good.replace('Asal=Android', 'Asal=KPOC', 1)]:
            with self.assertRaises(ValueError):
                fox_guest.validate_reports(bad)

    def test_test14_dt_size_and_delta(self):
        header = bytes(display.PAGE)
        dt = struct.pack('>II', 0xd7b7ab1e, 234593) + bytes(237568 - 8)
        with patch.object(display, 'layout', side_effect=lambda h, *other: h):
            self.assertEqual(display.payload_bytes(header, b'', dt, b'', b'', False), header)
            new = display.payload_bytes(header, b'', dt, b'', b'', True)
            self.assertEqual(new, header[:2100] + struct.pack('<I', 234593) + header[2104:])
        before = '/ {\n\tsspm@10400000 {\n\t};\n\t\t\tflashlight {\n\t\t\t};\n};'
        after = before.replace('sspm@10400000 {', 'sspm@10400000 {\n\t\tsspm_res_ram_start = <0x00>;'
                               '\n\t\tsspm_res_ram_size = <0x110000>;').replace(
                               'flashlight {', 'flashlight {\n\t\t\t\tstatus = "disabled";')
        with patch.object(board_dt, 'decode', side_effect=[before, after]):
            board_dt.check_delta('before', 'after')
        for bad in (before, after.replace('0x00', '0x71070000'), after + '\nother', after.replace('disabled', 'okay')):
            with patch.object(board_dt, 'decode', side_effect=[before, bad]), self.assertRaises(ValueError):
                board_dt.check_delta('before', 'bad')

    def test_diagnostic_remains_an_explicit_read_only_check(self):
        ids = {display.DRM: {'note_sha256': 'd' * 64}, display.LED: {'note_sha256': 'b' * 64}}
        script = (DLKM / 'cek11').read_bytes()
        text = display.diagnostic(script, ids).decode()
        for marker in ('d' * 64, 'b' * 64, '/sys/module/leds_mtk/notes/.note.gnu.build-id',
                       'DRM=$drm LED=$provider', 'print "AAL="', 'TEST13 / OrangeFox', 'sh /cek11',
                       'drm=TEST13', 'provider=TEST12'):
            self.assertEqual(text.count(marker), 1)
        for marker in ('TEST10', 'TEST11', display.DRM_NOTE, 'mount ', 'curl ', 'insmod ', 'setprop '):
            self.assertNotIn(marker, text)
        with self.assertRaises(ValueError):
            display.diagnostic(script + b'\n', ids)

    def test_only_pinned_modules_and_exact_checksum_rows(self):
        names = (display.DRM, display.LED)
        original = {n: n.encode() for n in names}
        new = {n: b'board ' + original[n] for n in names}

        def record(name, data):
            return display.replace_record(pair.REPACK['add_header'](name, 98), data)

        def sums(objects):
            return ''.join(f'{pair.sha(data)}  /lib/modules/{n}\n' for n, data in objects.items()).encode()

        rec = {'lib/modules/' + n: record(n, data) for n, data in original.items()}
        rec[display.SUMS] = record(display.SUMS, sums(original))
        rec['cek11'] = record('cek11', (DLKM / 'cek11').read_bytes())
        rec['recovery'] = record('recovery', b'keep')
        pins = {n: pair.sha(v) for n, v in original.items()}
        with patch.object(display, 'PROVIDERS', pins), patch.object(display, 'identity',
                                                                  return_value={'note_sha256': 'a' * 64}):
            updated = display.update(rec, new)
            self.assertEqual(list(rec), list(updated))
            self.assertEqual(updated['recovery'], rec['recovery'])
            self.assertEqual(updated[display.SUMS][1], sums(new))
            for bad in (original, new | {'extra.ko': b'extra'}, {display.LED: b'only LED'}):
                with self.assertRaises(ValueError):
                    display.update(rec, bad)
            for bad in (sums(new), sums(original) * 2, sums(original).replace(b'leds-', b'LEDs-')):
                with self.assertRaises(ValueError):
                    display.update(rec | {display.SUMS: record(display.SUMS, bad)}, new)
