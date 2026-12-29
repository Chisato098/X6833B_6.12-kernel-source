#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Index supplied stock ELF contracts and annotated instructions for source ports.

Never executes or modifies a stock module. Relocations expose call sites and
literal references, NOT inferred C prototypes or proof of hardware equivalence.
Existing audit hashes pin all input bytes. A completed index is not a completed
port/review, and a legacy struct cannot be reused solely because its name matches.
"""

import argparse
from bisect import bisect_right
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
from pathlib import Path
import re
import subprocess

from elftools.elf.elffile import ELFFile
from elftools.elf.relocation import RelocationSection


MODULE = re.compile(r'[A-Za-z0-9_-]+\.ko\Z')


def literal_at(data, offset, maximum=240):
    if not 0 <= offset < len(data):
        return None
    stop = data.find(b'\0', offset, min(len(data), offset + maximum + 1))
    if stop < 0:
        return None
    value = data[offset:stop]
    if not 2 <= len(value) <= maximum or any(c < 32 and c not in (9, 10, 13) or c > 126 for c in value):
        return None
    return value.decode('ascii')


def function_at(functions, offset, starts=None):
    if not functions:
        return None
    if starts is None:
        starts = [f['offset'] for f in functions]
    index = bisect_right(starts, offset) - 1
    if index >= 0:
        candidate = functions[index]
        if candidate['offset'] <= offset < candidate['offset'] + candidate['size']:
            return candidate['name']
    return None


def analyze(path):
    with path.open('rb') as stream:
        elf = ELFFile(stream)
        if (elf.elfclass != 64 or not elf.little_endian or
                elf['e_machine'] != 'EM_AARCH64' or elf['e_type'] != 'ET_REL'):
            raise ValueError('expected arm64 relocatable module: ' + path.name)
        symtab = elf.get_section_by_name('.symtab')
        if symtab is None:
            raise ValueError('missing symbols: ' + path.name)
        sections = list(elf.iter_sections())
        symbols = list(symtab.iter_symbols())
        functions, objects, grouped = [], [], {}
        for symbol in symbols:
            section_index = symbol['st_shndx']
            if not isinstance(section_index, int) or not symbol.name:
                continue
            section = sections[section_index]
            row = {'name': symbol.name, 'section': section.name,
                   'offset': symbol['st_value'], 'size': symbol['st_size'],
                   'binding': symbol['st_info']['bind']}
            if symbol['st_info']['type'] == 'STT_FUNC' and row['size']:
                content = section.data()[row['offset']:row['offset']+row['size']]
                row['instruction_bytes_sha256'] = hashlib.sha256(content).hexdigest()
                functions.append(row)
                grouped.setdefault(section_index, []).append(row)
            elif symbol['st_info']['type'] == 'STT_OBJECT':
                objects.append(row)
        for values in grouped.values():
            values.sort(key=lambda f: (f['offset'], -f['size'], f['name']))
        starts = {index: [f['offset'] for f in values] for index, values in grouped.items()}
        references = []
        for section in sections:
            if not isinstance(section, RelocationSection):
                continue
            target = sections[section['sh_info']]
            table = elf.get_section(section['sh_link'])
            for relocation in section.iter_relocations():
                symbol = table.get_symbol(relocation['r_info_sym'])
                offset = relocation['r_offset']
                row = {'section': target.name, 'offset': offset,
                       'function': function_at(grouped.get(section['sh_info'], []), offset,
                                               starts.get(section['sh_info'], [])),
                       'symbol': symbol.name, 'type': relocation['r_info_type']}
                index = symbol['st_shndx']
                if isinstance(index, int):
                    referenced = sections[index]
                    address = symbol['st_value'] + (relocation['r_addend'] if relocation.is_RELA() else 0)
                    row.update(target_section=referenced.name, target_offset=address)
                    if not referenced['sh_flags'] & 4 and referenced['sh_type'] == 'SHT_PROGBITS':
                        value = literal_at(referenced.data(), address)
                        if value is not None:
                            row['literal'] = value
                references.append(row)
        strings = []
        for section in sections:
            if (section['sh_type'] != 'SHT_PROGBITS' or section['sh_flags'] & 4 or
                    not section['sh_flags'] & 2 or section.name == '.modinfo'):
                continue
            for match in re.finditer(rb'[\x20-\x7e]{4,240}\x00', section.data()):
                strings.append({'section': section.name, 'offset': match.start(),
                                'value': match.group()[:-1].decode('ascii')})
    return {'stock_sha256': hashlib.sha256(path.read_bytes()).hexdigest(),
            'functions': sorted(functions, key=lambda f: (f['section'], f['offset'], f['name'])),
            'objects': sorted(objects, key=lambda f: (f['section'], f['offset'], f['name'])),
            'relocations': references, 'strings': strings}


def validate_inventory(stock, audit):
    rows = audit['modules']
    names = {p.name for p in stock.glob('*.ko')}
    if audit['stock_files'] != 209 or len(rows) != 209 or names != set(rows):
        raise ValueError('expected the pinned 209-file stock recovery inventory')
    for name, row in rows.items():
        if not MODULE.fullmatch(name):
            raise ValueError('invalid stock module name')
        path = stock / name
        if path.is_symlink() or not path.is_file():
            raise ValueError('stock module must be a regular file: ' + name)
        if hashlib.sha256(path.read_bytes()).hexdigest() != row['stock_interface']['sha256']:
            raise ValueError('stock input hash differs from audit: ' + name)
    return rows


def build(stock, audit, output, objdump='llvm-objdump', jobs=2):
    rows = validate_inventory(stock, audit)
    if output.exists() or output.is_symlink():
        raise ValueError('output must be a new directory')
    if jobs < 1:
        raise ValueError('jobs must be positive')
    output.mkdir(parents=True)

    def one(item):
        name, prior = item
        path = stock / name
        result = analyze(path)
        result['port_status'] = prior['status']
        result['candidate'] = prior['candidate']
        result['stock_interface'] = prior['stock_interface']
        result['semantic_review_complete'] = False
        # Focus instruction review on the remaining rows. Existing candidates
        # still get complete function/object/relocation/literal indexes.
        disassembly = prior['status'] in ('unresolved', 'held')
        if disassembly:
            with (output / (name + '.dis')).open('xb') as log:
                subprocess.run([objdump, '-dr', '--no-show-raw-insn', str(path)],
                               stdout=log, stderr=subprocess.PIPE, check=True)
        (output / (name + '.json')).write_text(json.dumps(result, indent=2) + '\n')
        if hashlib.sha256(path.read_bytes()).hexdigest() != result['stock_sha256']:
            raise ValueError('stock bytes changed during inspection: ' + name)
        return name, {'status': prior['status'], 'functions': len(result['functions']),
                      'objects': len(result['objects']), 'relocations': len(result['relocations']),
                      'strings': len(result['strings']), 'annotated_disassembly': disassembly,
                      'stock_sha256': result['stock_sha256'], 'semantic_review_complete': False}

    with ThreadPoolExecutor(max_workers=jobs) as pool:
        results = dict(pool.map(one, sorted(rows.items())))
    report = {'purpose': 'Read-only stock contract index for source-port work; NOT a finished port.',
              'stock_files': len(results), 'stock_unchanged': True,
              'function_count': sum(r['functions'] for r in results.values()),
              'relocation_count': sum(r['relocations'] for r in results.values()),
              'disassembled_remaining_rows': sum(r['annotated_disassembly'] for r in results.values()),
              'semantic_review_complete': False, 'modules': results}
    (output / 'index.json').write_text(json.dumps(report, indent=2) + '\n')
    print(f"Indexed {len(results)} pinned stock modules, {report['function_count']} functions, "
          f"{report['relocation_count']} relocations; {report['disassembled_remaining_rows']} remaining disassemblies.")
    print('Stock bytes unchanged. Indexing is NOT semantic review, hardware validation or a completed port.')
    return report


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('stock', type=Path)
    parser.add_argument('audit', type=Path)
    parser.add_argument('output', type=Path)
    parser.add_argument('--objdump', default='llvm-objdump')
    parser.add_argument('--jobs', type=int, default=2)
    args = parser.parse_args()
    build(args.stock, json.loads(args.audit.read_text()), args.output, args.objdump, args.jobs)
