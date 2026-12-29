# SPDX-License-Identifier: GPL-2.0-only
"""Read-only contract indexing tests with explicitly synthetic AArch64 ELF input."""
import hashlib
from pathlib import Path
import runpy
import subprocess
import tempfile
import unittest


CONTRACTS = runpy.run_path(str(Path(__file__).with_name('stock-contracts.py')))


class StockContractsTest(unittest.TestCase):
    def test_literals_require_terminated_bounded_printable_data(self):
        literal = CONTRACTS['literal_at']
        self.assertEqual(literal(b'prefix\0binding,value\0', 7), 'binding,value')
        self.assertEqual(literal(b'line\nvalue\0', 0), 'line\nvalue')
        for data, offset in ((b'abc', 0), (b'x\0', 0), (b'\xffabc\0', 0),
                             (b'abc\0', -1), (b'abc\0', 4), (b'x' * 241 + b'\0', 0)):
            with self.subTest(data=data, offset=offset):
                self.assertIsNone(literal(data, offset))

    def test_function_lookup_does_not_attribute_gaps_to_previous_function(self):
        functions = [{'name': 'one', 'offset': 8, 'size': 8},
                     {'name': 'two', 'offset': 24, 'size': 4}]
        lookup = CONTRACTS['function_at']
        for offset, expected in ((0, None), (8, 'one'), (15, 'one'), (16, None),
                                 (23, None), (24, 'two'), (27, 'two'), (28, None)):
            self.assertEqual(lookup(functions, offset), expected)
        self.assertIsNone(lookup([], 0))

    def test_actual_relocations_report_callsite_literal_and_unchanged_input(self):
        asm = r'''
.text
.global sample
.type sample, %function
sample:
  bl provider_api
  adrp x0, message
  add x0, x0, :lo12:message
  ret
.size sample, .-sample
.section .rodata,"a"
.type message, %object
message:
  .asciz "synthetic,device"
.size message, .-message
'''
        with tempfile.TemporaryDirectory(dir='/tmp/opencode') as temporary:
            path = Path(temporary) / 'synthetic.ko'
            subprocess.run(['clang', '--target=aarch64-linux-gnu', '-x', 'assembler', '-c', '-',
                            '-o', path], input=asm, text=True, check=True)
            before = path.read_bytes()
            result = CONTRACTS['analyze'](path)
            self.assertEqual(result['stock_sha256'], hashlib.sha256(before).hexdigest())
            self.assertEqual(path.read_bytes(), before)
            self.assertEqual([(f['name'], f['size']) for f in result['functions']], [('sample', 16)])
            self.assertEqual(len(result['relocations']), 3)
            self.assertEqual({r['function'] for r in result['relocations']}, {'sample'})
            self.assertTrue(any(r['symbol'] == 'provider_api' for r in result['relocations']))
            self.assertTrue(any(r.get('literal') == 'synthetic,device' for r in result['relocations']))
            self.assertTrue(any(s['value'] == 'synthetic,device' for s in result['strings']))

    def test_inventory_rejects_changed_missing_and_symlinked_inputs(self):
        with tempfile.TemporaryDirectory(dir='/tmp/opencode') as temporary:
            root = Path(temporary)
            rows = {}
            for i in range(209):
                path = root / f'synthetic-{i:03}.ko'
                path.write_bytes(b'explicitly synthetic inventory input')
                rows[path.name] = {'stock_interface': {
                    'sha256': hashlib.sha256(path.read_bytes()).hexdigest()}}
            audit = {'stock_files': 209, 'modules': rows}
            self.assertEqual(CONTRACTS['validate_inventory'](root, audit), rows)
            path = root / 'synthetic-000.ko'
            path.write_bytes(b'changed')
            with self.assertRaisesRegex(ValueError, 'hash differs'):
                CONTRACTS['validate_inventory'](root, audit)
            path.unlink()
            with self.assertRaisesRegex(ValueError, '209-file'):
                CONTRACTS['validate_inventory'](root, audit)
            path.symlink_to(root / 'synthetic-001.ko')
            with self.assertRaisesRegex(ValueError, 'regular file'):
                CONTRACTS['validate_inventory'](root, audit)
