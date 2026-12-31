# SPDX-License-Identifier: GPL-2.0-only
"""TEST13 updates from TEST11 are limited to DRM, LED, their manifest and the optional diagnostic."""
from pathlib import Path
import sys
import unittest
from unittest.mock import patch

DLKM = Path(__file__).resolve().parent / 'dlkm'
with patch.object(sys, 'path', [str(DLKM)] + sys.path):
    import display_image as display
    import pair


class DisplayImageTest(unittest.TestCase):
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
