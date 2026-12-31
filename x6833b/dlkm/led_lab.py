# SPDX-License-Identifier: GPL-2.0-only
"""Verify the LED provider used by both the OrangeFox and Android display paths."""
import json
import re
import struct
from elftools.elf.elffile import ELFFile

from build import HERE, REPORT, digest, module_export_records, module_versions, read_symvers
from pair import IMAGE_SHA, SYM_SHA, require

LED = 'leds-mtk.ko'
REFERENCE = 'b1767f140755947f537905b10439d08142ba4f390da268bb70c7018e44288a58'
EARLY = '54f9c4b2a96ffface154de1dcc8d7838f9663c45a420803e6f0660032e16de0f'


def prepare(src):
    driver = src / 'kernel_device_modules-6.12/drivers/leds'
    return {'Kbuild': HERE / 'leds/Kbuild', 'leds-mtk.c': driver / 'leds-mtk.c',
            'leds-mtk.h': driver / 'leds-mtk.h'}, [], {'leds-mtk'}


def functions(path):
    with path.open('rb') as stream:
        elf = ELFFile(stream)
        return {s.name: elf.get_section(s['st_shndx']).data()[s['st_value']:s['st_value'] + s['st_size']]
                for s in elf.get_section_by_name('.symtab').iter_symbols()
                if s['st_info']['type'] == 'STT_FUNC' and s['st_size']}


def compare_reference(ref, obj, source):
    """pr_fmt adds __LINE__ as the third argument to each log call."""
    before, after = functions(ref), functions(obj)
    require(before.keys() == after.keys(), 'BSP LED function set changed')
    log_lines = {source.count('\n', 0, m.end()) + 1
                 for m in re.finditer(r'\bpr_(?:info|notice)\([^;]*\);', source)}
    for name, code in before.items():
        require(len(code) == len(after[name]), 'BSP LED code size changed: ' + name)
        for offset in range(0, len(code), 4):
            a, b = (struct.unpack_from('<I', data, offset)[0] for data in (code, after[name]))
            # AArch64 MOVZ w2, #line (no shift). All other bytes must match.
            require(a == b or (a & 0xffe0001f == b & 0xffe0001f == 0x52800002 and
                                (b >> 5) & 0xffff in log_lines), 'BSP LED instructions changed: ' + name)


def verify(bundle, out, mode):
    ref, obj = bundle / 'modules' / LED, out / LED
    require(digest(ref) == REFERENCE and mode in ('base', 'target'), 'wrong BSP LED reference or mode')
    before, after = (REPORT['read_module'](p) for p in (ref, obj))
    require(all(getattr(before, k) == getattr(after, k) for k in
                ('vermagic', 'depends', 'aliases', 'softdeps', 'firmware')) and
            module_export_records(ref) == module_export_records(obj), 'changed LED providers or exports')
    imports, exports = module_versions(ref)
    if mode == 'base':
        compare_reference(ref, obj, (out / 'leds-mtk.c').read_text())
    else:
        kernel = read_symvers(bundle / 'vmlinux.symvers')
        imports.update({k: kernel[k] for k in ('__devm_add_action', 'devm_remove_action', 'strcmp')})
        del imports['krealloc_noprof']
    require(module_versions(obj)[0] == imports and len(exports) == 9, 'unexpected LED imports or exports')
    return {'reference': REFERENCE, 'imports': len(imports), 'exports': len(exports)}


def checked(bundle, target):
    meta = json.loads((target / 'build.json').read_text())
    files = prepare(HERE.parent.parent)[0]
    require(meta.get('leds') == 'target' and meta['image'] == IMAGE_SHA and
            meta['kernel_symvers'] == digest(bundle / 'vmlinux.symvers') == SYM_SHA and
            meta['modules'] == {LED: digest(target / LED)} and
            meta['sources'] == {name: digest(path) for name, path in files.items()} and
            meta['contract'] == verify(bundle, target, 'target'), 'LED target or inputs changed')
    return meta
