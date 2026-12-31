# SPDX-License-Identifier: GPL-2.0-only
"""Check the boundaries of the optional SELinux diagnostic build."""
import gzip
from pathlib import Path
import sys
import unittest
from unittest.mock import patch

DLKM = Path(__file__).resolve().parent / 'dlkm'
with patch.object(sys, 'path', [str(DLKM)] + sys.path):
    import diagnostic_boot as boot


class DiagnosticBootTest(unittest.TestCase):
    def test_only_debug_switch_and_bsp_certificate_path_may_change(self):
        baseline = b'CONFIG_SECURITY_SELINUX=y\nCONFIG_MODULE_SIG_KEY="certs/signing_key.pem"\n'
        trial = boot.DEBUG + baseline.replace(b'signing_key.pem', b'x6833b-bsp.pem')
        with patch.object(boot, 'CONFIG', boot.sha(baseline)):
            boot.check_config(trial)
            for bad in (baseline, trial + boot.DEBUG, trial.replace(b'SELINUX=y', b'SELINUX=n'),
                        trial.replace(b'x6833b-bsp', b'other'), trial + b'CONFIG_FOO=y\n'):
                with self.assertRaises(ValueError):
                    boot.check_config(bad)

    def test_require_one_embedded_config(self):
        raw = b'IKCFG_ST' + gzip.compress(boot.DEBUG) + b'IKCFG_ED'
        self.assertEqual(boot.config(b'prefix' + raw + b'suffix'), boot.DEBUG)
        for bad in (raw[:8], raw[8:], raw + raw, b''):
            with self.assertRaises(ValueError):
                boot.config(bad)

    def test_wrong_reference_rejected_before_parsing(self):
        with self.assertRaisesRegex(ValueError, 'expected TEST9'):
            boot.verify(b'ANDROID!', b'', b'')

    def test_release_must_keep_patch_level_and_use_exact_suffix(self):
        self.assertEqual(boot.RELEASE, b'6.12.121-android16-fontain-prjkt')
        original, table = b'original', b'symbols'

        def split(data):
            return bytes(4096), gzip.compress(data), b'init'

        with patch.multiple(boot, BOOT_SHA=boot.sha(original), IMAGE_SHA=boot.sha(original),
                            SYM_SHA=boot.sha(table)), patch.dict(boot.BOOT, split_boot=split,
                                                                 boot_payload=lambda *args: b'Linux'):
            for release in (b'6.12-android16-fontain-prjkt', b'6.12.121-android16-7-4k-x6833b-bsp',
                            boot.RELEASE + b'-dirty'):
                with self.subTest(release=release), self.assertRaisesRegex(ValueError, 'wrong BSP release'):
                    boot.verify(original, b'Linux version ' + release + b' (test)', table)

    def test_cmdline_or_ramdisk_cannot_be_modified(self):
        original, trial, table = b'old', b'new', b'module table'
        header = bytes(4096)
        with patch.object(boot, 'BOOT_SHA', boot.sha(original)), patch.object(boot, 'SYM_SHA', boot.sha(table)):
            for head, ramdisk in ((header[:44] + b'enforcing=0' + header[55:], b'init'),
                                  (header, b'different init')):
                def split(data):
                    if data == original:
                        return header, b'old gzip', b'init'
                    return head, b'new gzip', ramdisk
                with patch.dict(boot.BOOT, split_boot=split), self.assertRaisesRegex(ValueError, 'v4 kernel'):
                    boot.verify(original, trial, table)
