#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Extract only the pinned owner's numerical aging table for a source build.

No module instructions, executable sections, firmware or addresses are copied.
The output is a generated C header outside the source tree, never a stock .ko.
"""
import argparse
import hashlib
from pathlib import Path
import struct

from elftools.elf.elffile import ELFFile


STOCK_SHA256 = 'bddb23f62db6fb76882d35c4127013213d36c06adc48f17133a14dd473b21640'


def extract(stock, output):
    if hashlib.sha256(stock.read_bytes()).hexdigest() != STOCK_SHA256:
        raise ValueError('aging module does not match the owner-supplied stock hash')
    if output.exists():
        raise ValueError('refuse to replace an existing generated header')
    with stock.open('rb') as stream:
        elf = ELFFile(stream)
        if elf['e_machine'] != 'EM_AARCH64' or not elf.little_endian:
            raise ValueError('expected the pinned arm64 ELF')
        symbols = elf.get_section_by_name('.symtab').get_symbol_by_name('battery_aging_list')
        if len(symbols or []) != 1 or symbols[0]['st_size'] != 6 * 500 * 4:
            raise ValueError('stock table identity/size changed')
        symbol = symbols[0]
        section = elf.get_section(symbol['st_shndx'])
        if section.name != '.data' or section['sh_flags'] & 4:
            raise ValueError('table must be non-executable data')
        start = symbol['st_value']
        data = section.data()[start:start + symbol['st_size']]
        values = struct.unpack('<3000I', data)
    rows = [values[i * 500:(i + 1) * 500] for i in range(6)]
    if any(v > 1000 for v in values) or any(a < b for row in rows for a, b in zip(row, row[1:])):
        raise ValueError('unexpected numerical table bounds/order')
    lines = ['/* Generated from owner-supplied stock numerical data. */',
             '/* stock SHA256: ' + STOCK_SHA256 + ' */',
             'static const u32 tran_aging_stock_table[6][500] = {']
    for row in rows:
        lines.append('\t{')
        for i in range(0, 500, 20):
            lines.append('\t\t' + ', '.join(map(str, row[i:i + 20])) + ',')
        lines.append('\t},')
    lines.append('};')
    output.write_text('\n'.join(lines) + '\n')
    return {'stock_sha256': STOCK_SHA256, 'table_sha256': hashlib.sha256(data).hexdigest(),
            'header_sha256': hashlib.sha256(output.read_bytes()).hexdigest(),
            'rows': 6, 'columns': 500}


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('stock', type=Path)
    parser.add_argument('output', type=Path)
    args = parser.parse_args()
    print(extract(args.stock, args.output))
