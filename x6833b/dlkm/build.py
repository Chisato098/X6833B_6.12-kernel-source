#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Build isolated 6.12 lab modules with versioned exports from a checked BSP."""
import argparse
import gzip
import hashlib
import json
import os
from pathlib import Path
import re
import runpy
import shutil
import struct
import subprocess
import sys

from elftools.elf.elffile import ELFFile

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
from module_abi import module_export_records, module_versions, read_symvers
REPORT = runpy.run_path(str(HERE.parent / 'report-bsp.py'))

BOARD = {
    'fair': 'drivers/misc/transsion/tran_sched',
    'shrink_slabd': 'drivers/misc/transsion/shrink_slabd',
    'fs3xxx_haptic': 'drivers/misc/fs3xxx_haptic',
    'aw862xx_haptic': 'drivers/misc/haptic_nv',
    'mtk_gpueb': 'drivers/gpu/mediatek/gpueb',
    'vcp': 'drivers/misc/mediatek/vcp/rv',
    'mtk-scp-audio': 'sound/soc/mediatek/audio_scp',
    'mtk-scp-audiocommon': 'sound/soc/mediatek/audio_scp',
    'scp': 'drivers/misc/mediatek/scp/rv',
    'audio_ipi': 'drivers/misc/mediatek/audio_ipi',
}
BOARD_PROVIDERS = ('mtk_tinysys_ipi mtk-mbox irq-dbg clk-common mtk-smi-dbg vcp_status '
                   'system_heap emi-mpu mtk-afe-external aee_aed sec_debug '
                   'pinctrl-mtk-common-v2_debug adsp').split()
LOCAL_INPUTS = ('Kbuild', 'look_around.c', 'look_window.h', 'trans_sched.c', 'trans_sched_abi.h')
VCU_PROVIDERS = ('aee_aed mtk-vcodec-common mtk-cmdq-drv-ext iommu_gz '
                 'cmdq-sec-drv mtk_sec_heap').split()


def digest(p):
    return hashlib.sha256(p.read_bytes()).hexdigest()


def image_btf(image):
    """Extract the one complete, non-split BTF blob from an arm64 BSP Image."""
    blobs = []
    for match in re.finditer(b'\x9f\xeb\x01\x00\x18\x00\x00\x00', image):
        offset = match.start()
        if offset + 24 > len(image):
            continue
        types, type_len, strings, str_len = struct.unpack_from('<4I', image, offset + 8)
        start = offset + 24 + strings
        end = start + str_len
        if (types == 0 and type_len >= 12 and type_len % 4 == 0 and strings == type_len
                and str_len > 1 and end <= len(image) and image[start] == image[end - 1] == 0):
            blobs.append(image[offset:end])
    if len(blobs) != 1:
        raise ValueError('expected a single complete base BTF in the target Image')
    return blobs[0]


def board_sources(src):
    kbuild = (HERE / 'Kbuild').read_text().replace('\\\n', ' ')
    for mod, directory in BOARD.items():
        units = re.search(r'^' + re.escape(mod) + r'-y := (.+)$', kbuild, re.M)
        for obj in units[1].split() if units else [mod + '.o']:
            rel = Path(obj).with_suffix('.c')
            yield str(rel), src / 'kernel_device_modules-6.12' / directory / rel


def build(args):
    src = HERE.parent.parent
    out = args.out.resolve()
    bundle = args.bundle.resolve()
    gki = args.gki.resolve()
    if out.is_relative_to(HERE) or out.is_relative_to(gki) or out.is_relative_to(bundle):
        raise ValueError('use a separate output directory')
    out.mkdir(parents=True)
    local = read_symvers(gki / 'vmlinux.symvers')
    available = read_symvers(bundle / 'vmlinux.symvers')
    shared = local.keys() & available.keys()
    # Rust symbol names and the set of protected GKI exports vary between
    # these two builds. Every final import must also resolve on the BSP.
    if 'module_layout' not in shared or any(local[k] != available[k] for k in shared):
        raise ValueError('conflicting local and BSP vmlinux symbol versions')
    release = (bundle / 'kernel.release').read_text().strip()
    if (gki / 'include/config/kernel.release').read_text().strip() != release:
        raise ValueError('GKI release differs from the target')
    REPORT['check_image'](bundle / 'Image.gz', release, (bundle / 'module-cert.x509').read_bytes())
    image = gzip.decompress((bundle / 'Image.gz').read_bytes())
    base = out / 'target'
    base.mkdir()
    (base / 'vmlinux').write_bytes(image_btf(image))
    providers = ['transsion_tranlog']
    inputs = [HERE / name for name in LOCAL_INPUTS]
    expected = {'look_around', 'trans_sched'}
    if args.board:
        providers.extend(BOARD_PROVIDERS)
        expected.update(BOARD)
    if args.vcu:
        vcu = src / 'kernel_device_modules-6.12/drivers/media/platform/mtk-vcu'
        inputs = [HERE / 'vcu/Kbuild', vcu / 'mtk_vcu.c', vcu / 'mtk_vcodec_mem.c',
                  vcu / 'mtk_vcu.h', vcu / 'mtk_vcodec_mem.h']
        providers = VCU_PROVIDERS
        expected = {'mtk-vcu'}
        if args.vcu == 'guest-life':
            inputs.append(HERE / 'vcu/vcu_life.c')
            expected.add('vcu_life')
        elif args.vcu.startswith('guest'):
            inputs.append(HERE / 'vcu/vcu_peer.c')
            expected.add('vcu_peer')
    if args.peripheral:
        sources, providers, expected = peripheral_sources(src, args.peripheral)
    elif args.supply:
        supply = src / 'kernel_device_modules-6.12/drivers/power/supply'
        providers = ['pmic_lbat_service']
        expected = {'mt6358_battery', 'mtk_battery_manager'}
        names = ('mtk_battery mtk_battery_algo mtk_battery_coulomb_service mtk_battery_daemon '
                 'mtk_battery_interface mt6358-gauge mtk-battery-manager').split()
        sources = {n + '.c': supply / (n + '.c') for n in names}
        if args.supply == 'guest':
            del sources['mt6358-gauge.c'], sources['mtk-battery-manager.c']
            sources['gauge_probe.c'] = HERE / 'supply/gauge_probe.c'
            sources['gauge_probe.h'] = HERE / 'supply/gauge_probe.h'
            expected = {'gauge_test'}
        sources['Kbuild'] = HERE / 'supply/Kbuild'
        for name in ('mtk_battery.h', 'mtk_gauge.h', 'mtk_battery_daemon.h', 'x6833b_gauge.h',
                     'mtk_battery_table.h', 'rs4_battery_table.h'):
            sources[name] = supply / name
    elif args.codec:
        import codec_lab
        sources, providers, expected = codec_lab.prepare(src, out, args.codec)
    elif args.gpu:
        import gpu_lab
        sources, providers, expected = gpu_lab.prepare(src, out, args.gpu)
    elif args.leds:
        import led_lab
        sources, providers, expected = led_lab.prepare(src)
    elif args.drm:
        import drm_lab
        sources, providers, expected = drm_lab.prepare(src, out, args.drm)
    elif args.ports:
        import ports
        sources, providers, expected = ports.prepare(src, out, args.ports)
    else:
        if len({f.name for f in inputs}) != len(inputs):
            raise ValueError('duplicate source name')
        sources = {f.name: f for f in inputs}
        if args.board:
            for rel, f in board_sources(src):
                if rel in sources:
                    raise ValueError('duplicate board source: ' + rel)
                sources[rel] = f
    if (args.vcu or args.codec or '').endswith('base'):
        import codec_lab
        codec_lab.reference_sources(src, out, sources)
    for rel, f in sources.items():
        (out / rel).parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(f, out / rel)
    lines = []
    for name in providers:
        p = bundle / 'modules' / (name + '.ko')
        for sym, (crc, kind, ns) in module_export_records(p).items():
            if sym in available:
                raise ValueError(f'duplicate symbol {sym}')
            available[sym] = crc
            lines.append(f'{crc:#010x}\t{sym}\t{name}\t{kind}\t{ns}\n')
    extra = out / 'providers.symvers'
    extra.write_text(''.join(lines))
    env = dict(os.environ, LOCALVERSION='', KBUILD_GENDWARFKSYMS_STABLE='1')
    # External Kbuild leaves absolute paths in __FILE__, allocation tags
    # and DWARF. These also change the ELF build ID before --strip-debug.
    # Only remap compiler paths: keep the original filenames and module ABI.
    if (args.board or args.ports or args.leds or args.drm or args.gpu or args.codec or args.vcu or
            args.supply or args.peripheral):
        flags = [f'-fdebug-prefix-map={src}=/x6833b/kernel',
                 f'-fdebug-prefix-map={gki}=/x6833b/gki',
                 f'-ffile-prefix-map={out}=/x6833b/dlkm']
        env['KCFLAGS'] = ' '.join([env.get('KCFLAGS', ''), *flags]).strip()
    if args.tools:
        tools = args.tools.resolve()
        env['PATH'] = str(tools / 'bin') + os.pathsep + env['PATH']
        env['LD_LIBRARY_PATH'] = str(tools / 'lib64') + os.pathsep + env.get('LD_LIBRARY_PATH', '')
    if args.llvm:
        env['PATH'] = str(args.llvm.resolve()) + ':' + env['PATH']
    # Generate split BTF against the exact booted base. Distilling the local
    # GKI base cannot uniquely resolve several same-size BSP type names.
    cmd = ['make', '-s', '--no-print-directory', '-j4', '-C', src, 'ARCH=arm64', 'LLVM=1',
           f'O={gki}', f'M={out}', f'KBUILD_EXTRA_SYMBOLS={extra}', f'mixed-build-prefix={base}/',
           'RESOLVE_BTFIDS_FLAGS=--fatal_warnings', 'X6833B_BOARD=' + ('y' if args.board else 'n')]
    if args.gendwarfksyms:
        cmd.append(f'gendwarfksyms={args.gendwarfksyms.resolve()} --stable')
    if args.vcu:
        cmd.append('X6833B_VCU=' + args.vcu)
    if args.codec:
        cmd.append('X6833B_CODEC=' + args.codec)
    if args.drm:
        cmd.append('X6833B_DRM=' + args.drm)
    if args.leds:
        cmd.append('X6833B_LEDS=' + args.leds)
    if args.ports:
        cmd.append('X6833B_PORTS=' + args.ports)
    if args.gpu:
        cmd.append('X6833B_GPU=' + args.gpu)
    if args.supply:
        cmd.append('X6833B_SUPPLY=' + args.supply)
    if args.peripheral:
        cmd.append('X6833B_PERIPHERAL=' + args.peripheral)
    subprocess.run(cmd + ['modules'], env=env, check=True)
    modules = [out / (Path(l).stem + '.ko') for l in (out / 'modules.order').read_text().splitlines()]
    if {m.stem for m in modules} != expected or len(modules) != len(expected):
        raise ValueError('unexpected set of built modules')
    split = {}
    for m in modules:
        with m.open('rb') as stream:
            elf = ELFFile(stream)
            sec = elf.get_section_by_name('.BTF')
            if not sec or sec.data_size <= 24 or elf.get_section_by_name('.BTF.base'):
                raise ValueError(f'{m.name} requires BSP-specific split BTF')
            split[m.name] = hashlib.sha256(sec.data()).hexdigest()
    records = {m: module_versions(m) for m in modules}
    for m, (_, exports) in records.items():
        if available.keys() & exports.keys():
            raise ValueError(f'{m.name} duplicates a provider export')
        available.update(exports)
    for m, (imports, exports) in records.items():
        bad = [k for k, crc in imports.items() if available.get(k) != crc]
        if bad or b'vermagic=' + release.encode() + b' ' not in m.read_bytes():
            raise ValueError(f'{m.name} target ABI mismatch {bad}')
        print(f'{m.name} {len(imports)} imports, {len(exports)} exports')
    report = {'release': release, 'sources': {rel: digest(f) for rel, f in sources.items()},
              'providers': {n: digest(bundle / 'modules' / (n + '.ko')) for n in providers},
              'modules': {m.name: digest(m) for m in modules},
              'image': hashlib.sha256(image).hexdigest(), 'base_btf': digest(base / 'vmlinux'),
              'split_btf': split,
              'shared_versions': len(shared), 'kernel_symvers': digest(bundle / 'vmlinux.symvers'),
               'build_symvers': digest(gki / 'vmlinux.symvers')}
    if args.board:
        import ports
        report['tinysys'] = ports.verify_providers(bundle, out)
    if args.supply:
        report['supply'] = args.supply
    if args.peripheral:
        report['peripheral'] = args.peripheral
    if args.vcu:
        report['vcu'] = args.vcu
        reference = bundle / 'modules/mtk-vcu.ko'
        report['reference'] = digest(reference)
        if module_export_records(out / 'mtk-vcu.ko') != module_export_records(reference):
            raise ValueError('VCU exports changed; review the board configuration and headers')
    if args.codec:
        report['codec'] = args.codec
        report['contract'] = codec_lab.verify(bundle, out, args.codec)
    if args.drm:
        report['drm'] = args.drm
        if args.drm != 'guest':
            report['sources']['ddk.mk'] = digest(out / 'ddk.mk')
        if args.drm in ('base', 'target'):
            report['contract'] = drm_lab.verify_build(bundle, out, args.drm)
    if args.ports:
        report['ports'] = args.ports
        report['contract'] = ports.verify(bundle, out, args.ports)
    if args.gpu:
        report['gpu'] = args.gpu
        report['contract'] = gpu_lab.verify(bundle, out, args.gpu)
    if args.leds:
        report['leds'] = args.leds
        report['contract'] = led_lab.verify(bundle, out, args.leds)
    (out / 'build.json').write_text(json.dumps(report, indent=2) + '\n')


def peripheral_sources(src, name):
    misc = src / 'kernel_device_modules-6.12/drivers/misc'
    if name == 'haptic':
        directory = misc / 'haptic_nv'
        sources = {p.name: p for p in directory.iterdir() if p.suffix in ('.c', '.h')}
        targets = {'aw862xx_haptic'}
    elif name == 'cal':
        directory = misc / 'mediatek/cam_cal'
        sources = {n: directory / 'src/common/v2' / n for n in
                   ('eeprom_i2c_common_driver.c', 'eeprom_i2c_common_driver.h', 'eeprom_utils.c', 'eeprom_utils.h')}
        sources.update({n: directory / 'inc' / n for n in ('cam_cal.h', 'cam_cal_define.h')})
        sources['x6833b_eeprom.c'] = directory / 'src/custom/x6833b_eeprom.c'
        targets = {'camera_eeprom'}
    else:
        raise ValueError('unknown peripheral')
    sources['Kbuild'] = HERE / 'peripheral/Kbuild'
    return sources, [], targets


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('gki', 'bundle', 'out'):
        parser.add_argument(name, type=Path)
    parser.add_argument('--llvm', type=Path, help='Android LLVM bin directory')
    parser.add_argument('--tools', type=Path, help='Android kernel tools with bin/ and lib64/')
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument('--board', action='store_true', help='also compile board additions and their SCP/audio providers')
    mode.add_argument('--supply', choices=('base', 'target', 'guest'), help='MT6358 gauge and battery manager')
    mode.add_argument('--peripheral', choices=('haptic', 'cal'), help='isolated board peripheral')
    mode.add_argument('--vcu', choices=('base', 'guest-base', 'target', 'guest', 'guest-life'),
                      help='build only VCU for the board or diskless virt')
    mode.add_argument('--codec', choices=('base', 'guest-base', 'target', 'guest'),
                      help='build the MT6789 video decoder and encoder')
    mode.add_argument('--leds', choices=('base', 'target'), help='build the MTK LED core for the X6833B PWM driver')
    mode.add_argument('--gpu', choices=('sspm-base', 'sspm', 'mali-base', 'mali', 'peer', 'model', 'model-base'),
                      help='MT6789 SSPM and Mali JM providers or QEMU fixtures')
    mode.add_argument('--drm', choices=('base', 'target', 'guest', 'replay'),
                      help='isolated DRM reference, MT6789 translator, virtual DRM or HRT fixture')
    mode.add_argument('--ports', choices=('fps-base', 'fps', 'fps-test', 'pnp', 'perf', 'perf-test',
                                          'gc', 'gc-test', 'board-test', 'scp-test'),
                      help='isolated vendor_dlkm ports')
    parser.add_argument('--gendwarfksyms', type=Path, help='path to stable gendwarfksyms executable')
    build(parser.parse_args())
