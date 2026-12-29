# SPDX-License-Identifier: GPL-2.0-only
from pathlib import Path
import runpy
import tempfile
import unittest
from unittest.mock import patch


PHONE = runpy.run_path(str(Path(__file__).parent / 'recovery/e3/mount_candidate.py'))
CHECK = runpy.run_path(str(Path(__file__).parent / 'recovery/e3/check_log.py'))
entry, records, pad = (PHONE[n] for n in ('entry', 'records', 'pad'))


def archive(files, mode=0o100700, links=1):
    result = bytearray()
    for inode, (name, data) in enumerate(files.items(), 1):
        result.extend(entry(name, [inode, mode, 0, 0, links, 123] + [0] * 7, data))
    result.extend(entry('TRAILER!!!', [len(files) + 1, 0, 0, 0, 1] + [0] * 8, b''))
    return pad(bytes(result), 512)


class MountCandidateTest(unittest.TestCase):
    def baseline(self):
        return {
            'init.recovery.service.rc': b'service recovery /system/bin/recovery\n    disabled\n',
            'fox-stage': (b'original ROM and OEM checks\n/fox-view || stop_at view\n'
                          b'menu=$(timeout 4 /fox-menu "$choice") || menu=\n'
                          b'[ "${#menu}" -le 3072 ] || menu=\n'
                          b'original final checks and atomic publication\n'),
            'cek': (b"echo 'X6833B OrangeFox E2'\n"
                    b'case x in shell|view-state|property|publish) ;; esac\n'
                    b'$5=="/mnt/vendor/persist" && $3=="259:2"\n'
                    b'system_root|product|system_ext|vendor_root|vendor_dlkm|odm_dlkm|metadata_ro|persist_ro|tranfs|tr_\n'),
            'fox-menu': b'old menu', 'lib/modules/a.ko': b'original module',
            'lib/modules/modules.load': b'a.ko\n', 'vendor/bin/oem': b'original OEM binary',
            'sepolicy': b'original policy', 'fstab': b'original fstab',
            'fox-system': b'original system validation', 'fox-vendor': b'original vendor validation',
        }

    def combine(self, files=None, **kwargs):
        original = archive(files if files is not None else self.baseline(), **kwargs)
        current, changes, count = PHONE['assemble'](
            original, {'fox-menu': b'new menu', 'fox-mountns': b'new namespace helper'})
        return original, current, changes, count

    def test_only_explicit_changes_and_additions(self):
        original, current, changes, count = self.combine()
        before = {n: raw for n, f, d, raw in records(original)}
        after = {n: raw for n, f, d, raw in records(current)}
        self.assertEqual(set(after) - set(before), PHONE['ADDED'])
        self.assertFalse(set(before) - set(after))
        self.assertEqual({n for n in before if before[n] != after[n]}, PHONE['CHANGED'])
        self.assertEqual(count, len(self.baseline()) - 4)

    def test_kernel_modules_metadata_policy_and_oem_files_are_byte_identical(self):
        original, current, _, _ = self.combine()
        before = {n: raw for n, f, d, raw in records(original)}
        after = {n: raw for n, f, d, raw in records(current)}
        for name in ('lib/modules/a.ko', 'lib/modules/modules.load', 'vendor/bin/oem',
                     'sepolicy', 'fstab', 'fox-system', 'fox-vendor'):
            self.assertEqual(before[name], after[name])

    def test_replacement_metadata_preserved_and_helper_is_root_only(self):
        original, current, _, _ = self.combine()
        before = {n: f for n, f, d, raw in records(original)}
        after = {n: f for n, f, d, raw in records(current)}
        for name in PHONE['CHANGED']:
            self.assertEqual(before[name][:6], after[name][:6])
            self.assertEqual(before[name][7:], after[name][7:])
        self.assertEqual(after['fox-mountns'][1:5], [0o100700, 0, 0, 1])

    def test_stage_retains_all_checks_around_the_one_menu_call_site(self):
        files = self.baseline()
        old = files['fox-stage']
        current = PHONE['update_script']('fox-stage', old)
        start = old.index(b'menu=')
        end = old.index(b'original final checks')
        self.assertEqual(current[:start], old[:start])
        self.assertTrue(current.endswith(old[end:]))
        self.assertIn(b'/fox-mountns publish "$choice") || stop_at mountns', current)
        self.assertIn(b'[ -n "$menu" ]', current)

    def test_status_uses_actual_gui_namespace_without_changing_adbd(self):
        current = PHONE['update_script']('cek', self.baseline()['cek'])
        self.assertIn(b'/fox-mountns shell /cek --e3-ns && exit 0', current)
        self.assertIn(b'vendor|vendor_root', current)
        self.assertIn(b'metadata|metadata_ro|persist|persist_ro', current)
        self.assertNotIn(b'setprop', current)

    def test_rejects_already_modified_baseline(self):
        files = dict(self.baseline(), **{'fox-mountns': b'already added'})
        with self.assertRaisesRegex(ValueError, 'unexpected baseline'):
            self.combine(files)

    def test_rejects_hardlinked_replacements(self):
        with self.assertRaisesRegex(ValueError, 'non-hardlinked'):
            self.combine(links=2)

    def test_refuses_unknown_or_duplicate_stage_edit_sites(self):
        old = self.baseline()['fox-stage']
        for data in (b'unknown script', old + old):
            with self.assertRaisesRegex(ValueError, 'expected one instance'):
                PHONE['update_script']('fox-stage', data)

    def test_refuses_unexpected_service(self):
        with self.assertRaisesRegex(ValueError, 'expected one instance'):
            PHONE['update_script']('init.recovery.service.rc', b'service recovery /unknown\n')

    def test_refuses_unknown_helpers(self):
        with self.assertRaisesRegex(ValueError, 'exactly the two'):
            PHONE['assemble'](archive(self.baseline()), {'sepolicy': b'bad'})

    def test_rejects_wrong_input_before_creating_any_output(self):
        with tempfile.TemporaryDirectory() as d:
            root = Path(d)
            base, boot, output = (root / n for n in ('base', 'boot', 'output'))
            base.write_bytes(b'wrong image')
            boot.write_bytes(b'wrong boot')
            with self.assertRaisesRegex(ValueError, 'pinned E2'):
                PHONE['build'](base, boot, root, output, root / 'avbtool')
            self.assertFalse(output.exists())
            with patch.dict(PHONE['build'].__globals__, BASE_SHA256=PHONE['digest'](base.read_bytes())):
                with self.assertRaisesRegex(ValueError, 'paired E1/E2 boot'):
                    PHONE['build'](base, boot, root, output, root / 'avbtool')
            self.assertFalse(output.exists())

    def test_refuses_existing_output(self):
        with tempfile.TemporaryDirectory() as d:
            root = Path(d)
            with self.assertRaisesRegex(ValueError, 'new directory'):
                PHONE['build'](root, root, root, root, root)


class MountCandidateLogTest(unittest.TestCase):
    def output(self):
        lines = ['BOOT-TEST E3 private recovery namespace', 'BOOT-TEST E3 publish ready',
                 'BOOT-TEST E3 menu done']
        for name in sorted(CHECK['VOLUMES']['stock']):
            lines += [f'BOOT-TEST E3 mount /{name} value=RAM_{name}',
                      f'MINFO 50 37 259:1 / /{name} ro,nosuid,nodev,noexec,noatime - ext4 /dev/test ro,norecovery',
                      f'BOOT-TEST E3 volume /{name} errors=0']
        lines += ['BOOT-TEST E3 result=0', 'BOOT-TEST E3-Mount hashes=107',
                  'BOOT-TEST E3-Mount status=GUI authentication=untested', 'X6833B-QEMU done']
        return '\n'.join(lines) + '\n'

    def test_full_report_is_explicitly_not_a_physical_or_authentication_test(self):
        result = CHECK['verify_mount_candidate'](self.output(), 'stock')
        self.assertEqual(len(result['volumes']), 6)
        self.assertEqual(result['unchanged_module_records'], 107)
        self.assertFalse(result['physical_validation'])
        self.assertFalse(result['oem_authentication_tested'])

    def test_zero_volumes_missing_phases_duplicates_and_bad_layout_are_rejected(self):
        text = self.output()
        invalid = [text.replace('BOOT-TEST E3 publish ready\n', ''),
                   text + 'BOOT-TEST E3 result=0\n',
                   '\n'.join(line for line in text.splitlines() if ' volume ' not in line),
                   text.replace('MINFO ', 'not-mountinfo ')]
        for output in invalid:
            with self.subTest(output=output[:100]), self.assertRaises(ValueError):
                CHECK['verify_mount_candidate'](output, 'stock')
        with self.assertRaises(ValueError):
            CHECK['verify_mount_candidate'](text, 'absent')

    def test_cannot_hide_errors_in_an_otherwise_successful_log(self):
        for error in ('WARNING: CPU: 0', 'BOOT-TEST E3 result=1',
                      'BOOT-TEST E3 FAIL unmount', 'RESIDUAL /vendor'):
            with self.subTest(error=error), self.assertRaises(ValueError):
                CHECK['verify_mount_candidate'](self.output() + error, 'stock')

    def test_refuses_writable_mounts_and_ext4_journal_replay(self):
        for text in (self.output().replace(' ro,nosuid', ' rw,nosuid'),
                     self.output().replace('ro,norecovery', 'ro')):
            with self.assertRaisesRegex(ValueError, 'mountinfo'):
                CHECK['verify_mount_candidate'](text, 'stock')
