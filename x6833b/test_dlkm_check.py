# SPDX-License-Identifier: GPL-2.0-only
"""Local-only ADB and read-only TEST9 fixtures; never access a device."""
import contextlib
import gzip
import io
from pathlib import Path
import runpy
import struct
import subprocess
import tempfile
import unittest
from unittest.mock import patch
import zipfile

HERE = Path(__file__).resolve().parent
C = runpy.run_path(str(HERE / 'dlkm/check/cek.py'))
SHA = C['sha']
PROBE = (C['HERE'] / 'cek.sh').read_text(encoding='ascii')


class CheckTest(unittest.TestCase):
    def setUp(self):
        self.btf = struct.pack('<HBB5I', 0xeb9f, 1, 0, 24, 0, 12, 12, 3) + bytes(12) + b'\0a\0'
        self.image = (bytes(56) + b'ARM\x64' + b'Linux version ' + C['RELEASE'].encode() +
                      b' test\0' + C['NOTE'] + self.btf + bytes(1 << 20))
        self.payload = gzip.compress(self.image, compresslevel=0)
        self.header = bytearray(4096)
        struct.pack_into('<8s4I', self.header, 0, b'ANDROID!', len(self.payload), 32768, 0, 1584)
        struct.pack_into('<I', self.header, 40, 4)
        self.text = (f"slot=_a\nkernel_id={C['ID']}\nrelease={C['RELEASE']}\n"
                     f"vendor_boot_a_sha256={C['VENDOR_BOOT']}\n"
                     f"boot_a_sha256={C['REFERENCE']}\nbtf_sha256={SHA(self.btf)}\n"
                     'status=TEST9_TERVERIFIKASI\n')

    def test_limits(self):
        self.assertEqual(C['kernel_size'](self.header), len(self.payload))
        for off, value in [(0, 0), (8, 0), (8, 49 << 20), (12, 64 << 20), (20, 1200), (40, 3)]:
            bad = self.header.copy()
            struct.pack_into('<I', bad, off, value)
            with self.subTest(off=off), self.assertRaises(ValueError):
                C['kernel_size'](bad)
        for text in ['', self.text + 'STOP=test9', 'slot=_b\n' + self.text,
                     self.text.replace('_a\n', '_b\n'), self.text.replace(C['ID'], 'other'),
                     self.text.replace(C['VENDOR_BOOT'], '1' * 64)]:
            with self.assertRaises(ValueError):
                C['parse'](text)

    def test_kernel_identity_and_btf(self):
        fields = C['parse'](self.text)
        self.assertEqual(C['verify_image'](self.payload, fields), SHA(self.image))
        for marker in [b'ARM\x64', C['NOTE'], self.btf, C['RELEASE'].encode()]:
            with self.assertRaises(ValueError):
                C['verify_image'](gzip.compress(self.image.replace(marker, b'BAD')), fields)

    def test_capture_is_limited_to_header_and_kernel(self):
        blocks = (len(self.payload) + 4095) // 4096
        commands = {
            f"dd if={C['BOOT']} bs=4096 count=1 2>/dev/null": bytes(self.header),
            f"dd if={C['BOOT']} bs=4096 skip=1 count={blocks} 2>/dev/null": self.payload.ljust(blocks * 4096, b'\0'),
            f"sha256sum {C['BOOT']}": f"{C['REFERENCE']}  {C['BOOT']}\n".encode(),
        }

        def read(argv, timeout):
            self.assertEqual(argv[:2], ['fixture-adb', 'exec-out'])
            return commands[argv[2]]

        with tempfile.TemporaryDirectory() as d, contextlib.redirect_stdout(io.StringIO()), \
                patch.object(subprocess, 'run') as proc, patch.object(subprocess, 'check_output', read):
            proc.return_value = subprocess.CompletedProcess([], 0, self.text.encode())
            out = Path(d) / 'ok'
            C['collect']('fixture-adb', out, True)
            self.assertEqual(proc.call_args.args[0], ['fixture-adb', 'shell', '-T', 'sh', '-s'])
            self.assertEqual(proc.call_args.kwargs['input'], PROBE.encode())
            with zipfile.ZipFile(out / 'kernel-test9.zip') as z:
                self.assertEqual(z.namelist(), ['cek.txt', 'Image.gz'])
                self.assertEqual(z.read('Image.gz'), self.payload)
            with self.assertRaises(FileExistsError):
                C['collect']('fixture-adb', out, True)
            commands[f"sha256sum {C['BOOT']}"] = b'changed'
            with self.assertRaisesRegex(ValueError, 'berubah'):
                C['collect']('fixture-adb', Path(d) / 'bad', True)
            self.assertFalse((Path(d) / 'bad/kernel-test9.zip').exists())

    def test_probe(self):
        # Simulated shell commands and paths only. Preserve all decision logic,
        # including the exact real recovery marker and both build IDs.
        sha = SHA((HERE / 'recovery/test8/test9-check.sh').read_bytes())
        self.assertIn(sha, PROBE)
        stubs = '''
id() { echo 0; }
getprop() {
    case "$1" in
    ro.bootmode) echo recovery ;; ro.product.device) echo Infinix-X6833B ;;
    ro.boot.hardware) echo mt6789 ;; ro.boot.slot_suffix) echo SLOT ;; esac
}
uname() { echo RELEASE; }
od() {
    case "$4" in
    */notes) echo 040000001400000003000000474e5500KERNEL ;;
    *) echo 040000001400000003000000474e5500349e85047c4641090aaa25a00a2994927c989e93 ;; esac
}
sha256sum() {
    case "$1" in
    /test9-check.sh) echo MARKER ;;
    /lib/modules/zram.ko) echo bfdb55a2b0ecd21f4a939521c4d0d6bf77e90e2d99fe9c88290c4ee3e6ebf10d ;;
    */vendor_boot_a) echo e431b3cdcef11b0bf2ca5ffd4a8811f368768e58456aa923f437bb449c1e421d ;;
    */boot_a) echo REF ;; esac
}
readlink() { echo /dev/block/sdc17; }
cat() { echo 131072; }
'''.replace('MARKER', sha).replace('REF', C['REFERENCE']).replace('RELEASE', C['RELEASE'])
        script = PROBE.replace('[ -x /system/bin/recovery ]', 'true').replace('[ -b "$path" ]', 'true')
        script = script.replace('[ -r /test9-check.sh ]', 'true').replace('/sys/', '/nonexistent/')
        script = script.replace('/proc/', '/dev/null-')
        for slot, kernel, result in [('_a', C['ID'], 'status=TEST9_TERVERIFIKASI'),
                                     ('_b', C['ID'], 'STOP=slot'), ('_a', '0' * 40, 'STOP=kernel_id')]:
            code = stubs.replace('SLOT', slot).replace('KERNEL', kernel) + script
            with self.subTest(slot=slot, result=result):
                proc = subprocess.run(['sh', '-s'], input=code, capture_output=True, text=True)
                self.assertEqual(proc.stdout.strip().splitlines()[-1], result, proc.stderr)
                if slot == '_a' and kernel == C['ID']:
                    self.assertEqual(C['parse'](proc.stdout)['kernel_id'], C['ID'])
                else:
                    self.assertNotIn('boot_a_sha256', proc.stdout)
                    self.assertNotEqual(proc.returncode, 0)
