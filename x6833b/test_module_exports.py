# SPDX-License-Identifier: GPL-2.0-only
"""Synthetic ELF regression tests for original provider CRC/GPL/namespace data."""
from pathlib import Path
import runpy
import subprocess
import tempfile
import unittest

from module_abi import module_export_records


BUILD = runpy.run_path(str(Path(__file__).with_name('build-recovery-local.py')))
REPORT = BUILD['REPORT']
MAGIC = '6.12.121-fixture-x6833b-bsp SMP preempt mod_unload modversions aarch64'


class ProviderMetadataTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory(dir='/tmp/opencode')
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        (self.root / 'modules').mkdir()

    def module(self, name, *, depends='', imports=(), exports=(), extra='', magic=MAGIC):
        path = self.root / 'modules' / (name + '.ko')
        asm = (f'.section .modinfo,"a"\n.asciz "name={name}"\n'
               f'.asciz "vermagic={magic}"\n.asciz "depends={depends}"\n'
               '.section __versions,"a"\n.quad 0x1234\n.asciz "module_layout"\n.balign 64\n')
        for symbol, crc in imports:
            asm += f'.quad {crc}\n.asciz "{symbol}"\n.balign 64\n'
        for symbol, crc, gpl, namespace in exports:
            section = '__kcrctab_gpl' if gpl else '__kcrctab'
            asm += (f'.section {section},"a"\n__crc_{symbol}:\n.long {crc}\n'
                    f'.section __ksymtab_strings,"a"\n__kstrtabns_{symbol}:\n'
                    f'.asciz "{namespace}"\n')
        subprocess.run(['clang', '--target=aarch64-linux-gnu', '-x', 'assembler', '-c', '-',
                        '-o', path], input=asm + extra, text=True, check=True)
        return path

    def test_real_elf_preserves_crc_gpl_and_namespace(self):
        path = self.module('provider', exports=[('plain', 0x12345678, False, ''),
                                                ('restricted', 0x87654321, True, 'BUS_API')])
        self.assertEqual(module_export_records(path), {
            'plain': (0x12345678, 'EXPORT_SYMBOL', ''),
            'restricted': (0x87654321, 'EXPORT_SYMBOL_GPL', 'BUS_API'),
        })
        mod = REPORT['read_module'](path)
        self.assertEqual(BUILD['provider_symvers']([mod]),
                         '0x12345678\tplain\tprovider\tEXPORT_SYMBOL\t\n'
                         '0x87654321\trestricted\tprovider\tEXPORT_SYMBOL_GPL\tBUS_API\n')

    def test_export_without_namespace_metadata_is_rejected(self):
        path = self.module('missing', extra='.section __kcrctab,"a"\n__crc_api:\n.long 7\n')
        with self.assertRaisesRegex(ValueError, 'missing export namespace'):
            module_export_records(path)

    def test_unterminated_namespace_is_rejected(self):
        path = self.module('truncated', extra=(
            '.section __kcrctab,"a"\n__crc_api:\n.long 7\n'
            '.section __ksymtab_strings,"a"\n__kstrtabns_api:\n.ascii "API"\n'))
        with self.assertRaisesRegex(ValueError, 'invalid export namespace'):
            module_export_records(path)

    def test_unsafe_namespace_is_rejected(self):
        path = self.module('unsafe', exports=[('api', 7, True, 'BUS-API')])
        with self.assertRaisesRegex(ValueError, 'unsafe export namespace'):
            module_export_records(path)

    def test_duplicate_provider_exports_are_never_fabricated_or_merged(self):
        paths = [self.module(name, exports=[('api', 7, True, '')]) for name in ('one', 'two')]
        with self.assertRaisesRegex(ValueError, 'duplicate provider export'):
            BUILD['provider_symvers']([REPORT['read_module'](p) for p in paths])

    def test_transitive_closure_uses_actual_elf_dependencies_and_versions(self):
        self.module('base', exports=[('base_api', 0x5678, True, 'BUS_API')])
        path = self.module('top', depends='base', imports=[('base_api', 0x5678)],
                           exports=[('top_api', 0x9abc, False, '')])
        closure = BUILD['provider_closure'](self.root, [path], MAGIC.split()[0],
                                             {'module_layout': 0x1234})
        self.assertEqual([m.path.stem for m in closure], ['base', 'top'])
        records = BUILD['provider_symvers'](closure)
        self.assertIn('0x00005678\tbase_api\tbase\tEXPORT_SYMBOL_GPL\tBUS_API\n', records)
        self.assertIn('0x00009abc\ttop_api\ttop\tEXPORT_SYMBOL\t\n', records)

    def test_provider_crc_mismatch_stops_build(self):
        self.module('base', exports=[('api', 0x5678, True, '')])
        path = self.module('wrong', depends='base', imports=[('api', 0x7777)])
        with self.assertRaisesRegex(ValueError, 'provider ABI failure'):
            BUILD['provider_closure'](self.root, [path], MAGIC.split()[0],
                                        {'module_layout': 0x1234})

    def test_missing_or_mismatched_provider_is_rejected(self):
        path = self.module('top', depends='absent')
        with self.assertRaisesRegex(ValueError, 'missing from build outputs'):
            BUILD['provider_closure'](self.root, [path], MAGIC.split()[0],
                                        {'module_layout': 0x1234})
        with self.assertRaisesRegex(ValueError, 'provider release differs'):
            BUILD['provider_closure'](self.root, [path], 'other-x6833b-bsp',
                                        {'module_layout': 0x1234})

    def test_symlink_provider_cannot_substitute_input(self):
        path = self.module('real')
        link = path.with_name('link.ko')
        link.symlink_to(path)
        with self.assertRaisesRegex(ValueError, 'actual regular'):
            BUILD['provider_closure'](self.root, [link], MAGIC.split()[0],
                                        {'module_layout': 0x1234})
