#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Compare stock/BSP DRM ioctl tables and verify isolated X6833B builds."""
import argparse
import json
from pathlib import Path
import re
import struct

from elftools.elf.elffile import ELFFile

from build import HERE, REPORT, digest, module_export_records, module_versions, read_symvers

DDK = '8123fad093a7d01de98747d8bb7127c9279a7e90b4bc79220430f518051b6fd4'
STOCK = 'ede60a1500357a8fa0f955a35dd74b94a97a2414a0bf4d7ca68b3e2ab0f95c30'
BSP = '4d055d9db6680ba6d50e4e1e778b2bfb1531ab31003ee9634ae0cd53a46c653e'
TEST9 = 'aed74283b0bab433fa339800c6acd6ca8103f680808fc2a5cf270829010473b7'
PROVIDERS = '''tinysys-scmi mmprofile mtk-mml mtk-cmdq-drv-ext mtk-icc-core mtk_dramc
mtk-smi leds-mtk aee_aed mtk-smi-dbg mmqos-common mtk_slbc mtk-mm-monitor-controller
mtk-mmdvfs-debug mtk_sync mtk-afe-external iommu_debug system_heap drm_dma_helper
mtk_panel_ext mtk_disp_notify clk-common mrdump mtk-mmdvfs drm_display_helper mcDrvModule'''.split()
DRM = 'mediatek-drm.ko'
PEER = 'x6833b_drm_test.ko'
REPLAY = 'x6833b_hrt_test.ko'
PQ_ENGINES = ('aal', 'ccorr', 'color', 'gamma', 'dither')
SIZES = {'MTK_LAYERING_RULE': (168, 368), 'MTK_GET_SESSION_INFO': (16, 68),
         'MTK_MML_GEM_SUBMIT': (544, 720), 'MTK_GET_CHIST': (7268, 7276),
         'MTK_GET_PANELS_INFO': (32, 48)}


def prepare(src, out, mode):
    """Keep the DDK source order, local includes and subdirectories intact."""
    drm = src / 'kernel_device_modules-6.12/drivers/gpu/drm/mediatek/mediatek_v2'
    files = {'Kbuild': HERE / 'drm/Kbuild'}
    if mode in ('target', 'guest', 'replay'):
        for name in ('x6833b_drm.c', 'x6833b_drm.h', 'x6833b_pq.c'):
            files[name] = drm / name
    if mode == 'guest':
        files['drm_peer.c'] = HERE / 'drm/drm_peer.c'
        return files, [], {Path(PEER).stem}
    if mode not in ('base', 'target', 'replay') or digest(drm / 'BUILD.bazel') != DDK:
        raise ValueError('review the DRM build rules and variant')
    rules = (drm / 'BUILD.bazel').read_text().split('name = "mediatek-drm",')[1].split('ko_deps =')[0]
    units = re.findall(r'"([\w/]+\.c)"', rules.split('includes =')[0])
    units.extend(('ca/tlcDpHdcp.c', 'mtk_dp_hdcp1x.c', 'mtk_dp_hdcp2.c'))
    if len(units) != 81 or len(set(units)) != 81:
        raise ValueError('unexpected DRM compilation units')
    files.update({unit: drm / unit for unit in units})
    includes = dict.fromkeys(re.findall(r'"(-I[^" ]+)"', rules))
    warnings = re.findall(r'^\s*"(-Wno-[^" ]+)"', rules, re.M)
    (out / 'ddk.mk').write_text('mediatek-drm-y := ' + ' '.join(n[:-2] + '.o' for n in units) +
                                '\nddk-includes := ' + ' '.join(includes) +
                                '\nddk-warnings := ' + ' '.join(warnings) + '\n')
    if mode == 'replay':
        for name in ('drm_replay.c', 'pq_replay.c', 'pq_replay.h', 'kms_replay.h',
                     'replay_ovl.c', 'replay_crtc.c', 'replay_drv.c', 'replay_fence.c'):
            files[name] = HERE / 'drm' / name
        for engine in PQ_ENGINES:
            files[f'replay_{engine}.c'] = HERE / 'drm/replay_component.c'
        return files, PROVIDERS, {Path(REPLAY).stem}
    return files, PROVIDERS, {Path(DRM).stem}


def table(path):
    """Resolve the names in the AArch64 relocatable drm_ioctl_desc array."""
    with path.open('rb') as stream:
        elf = ELFFile(stream)
        if elf['e_machine'] != 'EM_AARCH64' or elf['e_type'] != 'ET_REL' or not elf.little_endian:
            raise ValueError('expected an arm64 DRM object')
        symbols = elf.get_section_by_name('.symtab')
        (array,) = symbols.get_symbol_by_name('mtk_ioctls') or []
        start, size, section = (array[k] for k in ('st_value', 'st_size', 'st_shndx'))
        raw = elf.get_section(section).data()[start:start + size]
        if len(raw) != size or not 0 < size <= 96 * 24 or size % 24:
            raise ValueError('bad ioctl table extent')
        (relocs,) = [s for s in elf.iter_sections() if s['sh_type'] == 'SHT_RELA' and s['sh_info'] == section]
        names, handlers, sections = {}, set(), {}
        for rel in relocs.iter_relocations():
            pos = rel['r_offset'] - start
            if not 0 <= pos < size:
                continue
            idx, off = divmod(pos, 24)
            sym = symbols.get_symbol(rel['r_info_sym'])
            sh = sym['st_shndx']
            if rel['r_info_type'] != 257 or not isinstance(sh, int):  # R_AARCH64_ABS64
                raise ValueError('unknown ioctl relocation')
            if off == 8 and idx not in handlers and elf.get_section(sh)['sh_flags'] & 4:
                handlers.add(idx)
                continue
            if off != 16 or idx in names:
                raise ValueError('unexpected ioctl field')
            if sh not in sections:
                sections[sh] = elf.get_section(sh).data()
            p = rel['r_addend'] + sym['st_value']
            if p < 0 or p >= len(sections[sh]):
                raise ValueError('ioctl name outside string section')
            name, end, _ = sections[sh][p:p + 128].partition(b'\0')
            if not end or not re.fullmatch(rb'MTK_[A-Z0-9_]+', name):
                raise ValueError('invalid MediaTek ioctl name')
            names[idx] = name.decode('ascii')
        result = {}
        for i, (cmd, flags, fn, label) in enumerate(struct.iter_unpack('<IIQQ', raw)):
            if not (cmd or flags or fn or label):
                continue
            if cmd & 0xffff != 0x6440 + i or fn or label or i not in names:
                raise ValueError('unexpected command slot')
            result[i] = {'name': names[i], 'cmd': cmd, 'size': (cmd >> 16) & 0x3fff, 'flags': flags}
        if result.keys() != handlers or handlers != names.keys():
            raise ValueError('missing ioctl callback or name')
        return result


def compare(stock, bsp):
    if digest(stock) != STOCK or digest(bsp) not in (BSP, TEST9):
        raise ValueError('use the X6833B stock and TEST9 DRM modules')
    a, b = table(stock), table(bsp)
    shared = sorted(a.keys() & b.keys())
    delta = {a[i]['name']: (a[i]['size'], b[i]['size']) for i in shared if a[i]['cmd'] != b[i]['cmd']}
    if ((len(a), len(b), len(shared)) != (62, 47, 29) or delta != SIZES or
            any(a[i]['name'] != b[i]['name'] for i in shared)):
        raise ValueError('review the stock/BSP DRM mapping')
    return {'stock': a, 'bsp': b, 'changed_sizes': delta,
            'stock_only': [a[i]['name'] for i in sorted(a.keys() - b.keys())],
            'bsp_only': [b[i]['name'] for i in sorted(b.keys() - a.keys())]}


def board_entry_points(path):
    """Check actual file_operations targets, not just the presence of the converter."""
    with path.open('rb') as stream:
        elf = ELFFile(stream)
        symbols = elf.get_section_by_name('.symtab')
        (ops,) = symbols.get_symbol_by_name('mtk_drm_fops') or []
        (relocs,) = [s for s in elf.iter_sections() if s['sh_type'] == 'SHT_RELA' and
                     s['sh_info'] == ops['st_shndx']]
        pointers = {}
        for rel in relocs.iter_relocations():
            offset = rel['r_offset'] - ops['st_value']
            if not 0 <= offset < ops['st_size']:
                continue
            if offset in pointers or rel['r_info_type'] != 257 or rel['r_addend']:
                raise ValueError('unexpected DRM file_operations relocation')
            pointers[offset] = symbols.get_symbol(rel['r_info_sym']).name
        code = {}
        for name in ('init_module', 'cleanup_module', 'mtk_drm_bind', '_mtk_mipi_dsi_read_gce'):
            (sym,) = symbols.get_symbol_by_name(name) or []
            if sym['st_info']['type'] != 'STT_FUNC' or not sym['st_size']:
                raise ValueError('missing board function ' + name)
            start = sym['st_value']
            code[name] = elf.get_section(sym['st_shndx']).data()[start:start + sym['st_size']]
        return pointers, code


def verify_build(bundle, out, mode):
    ref, new = bundle / 'modules' / DRM, out / DRM
    if mode not in ('base', 'target') or digest(ref) != BSP:
        raise ValueError('wrong DRM reference or mode')
    before, after = [REPORT['read_module'](p) for p in (ref, new)]
    if (any(getattr(before, k) != getattr(after, k) for k in
            ('vermagic', 'depends', 'aliases', 'softdeps', 'firmware')) or
            module_export_records(ref) != module_export_records(new) or table(ref) != table(new)):
        raise ValueError('DRM providers, exports or ioctl flags changed')
    imports, exports = module_versions(ref)
    staged = module_versions(new)[0]
    if mode == 'target':
        imports['drm_ioctl_kernel'] = read_symvers(bundle / 'vmlinux.symvers')['drm_ioctl_kernel']
    if imports != staged or len(exports) != 110 or len(before.depends) != 26:
        raise ValueError('unexpected display ABI changes')
    pointers, code = board_entry_points(ref)
    if (pointers.get(80), pointers.get(88)) != ('drm_ioctl', 'mtk_drm_compat_ioctl'):
        raise ValueError('review the BSP file_operations layout')
    if mode == 'target':
        pointers[80] = pointers[88] = 'x6833b_drm_ioctl'
    if board_entry_points(new) != (pointers, code):
        raise ValueError('wrong DRM ioctl routing, platform entry points or DSI configuration')
    with new.open('rb') as stream:
        symbols = ELFFile(stream).get_section_by_name('.symtab')
        for name in ('x6833b_drm_ioctl', 'x6833b_run_layers', 'x6833b_read_panels'):
            if bool(symbols.get_symbol_by_name(name)) != (mode == 'target'):
                raise ValueError('wrong variant: ' + name)
    return {'reference': BSP, 'rules': DDK, 'imports': len(staged), 'exports': len(exports),
            'providers': len(before.depends), 'ioctls': len(table(ref))}


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('stock', type=Path)
    parser.add_argument('bsp', type=Path)
    print(json.dumps(compare(**vars(parser.parse_args())), indent=2))
