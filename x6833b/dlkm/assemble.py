#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Build a second-stage X6833B 115SP08 module tree for the existing HX/E2 pair."""
import argparse
from collections import Counter
import gzip
import hashlib
import json
from pathlib import Path
import re
import runpy
import shutil
import struct
import subprocess
import sys

from elftools.elf.elffile import ELFFile

PORT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(PORT))
from module_abi import SIGNATURE, check_versions, read_symvers, verify_signatures

REF = runpy.run_path(str(PORT / 'verify-candidates.py'))
R = REF['REPORT']
key = R['module_name']
IMAGE_SHA = 'afcdb9059cdcca6dffae65237cb3f2d8d3ff466920c6ecadc57567aa554e9d2d'
RELEASE = '6.12.121-android16-7-4k-x6833b-bsp'
MAGIC = RELEASE + ' SMP preempt mod_unload modversions aarch64'
BASE = '/vendor_dlkm/lib/modules/'

# These files are loaded with insmod by init.*.rc. The second stage must
# have loaded all earlier providers before vendor.connsys.driver.ready.
LATE = ('connfem', 'wmt_drv', 'gps_pwr', 'wmt_chrdev_wifi', 'wlan_drv_gen4m_6789',
        'bt_drv_connac1x', 'fmradio_drv_mt6631_6635', 'gps_drv_stp')
# DT and runtime requirements normally provided by the 169-entry stock
# ramdisk. E2 contains only 107 modules. Never put a copy of those in DLKM.
BOARD = '''bootprof mtk-socinfo clk-mt6789-mfgcfg clk-mt6789-audiosys
            clk-fmeter-mt6789 clkbuf mtk_dcm mt6789_dcm mediatek-cpufreq-hw
            rpmb-mtk mt6577_auxadc mtk-swpm-perf-arm-pmu-legacy
            tran_common_class charger_class adapter_class mtk_charger_algorithm_class
            rt9471 mtk_chg_type_det mtk_pd_adapter mtk_charger_framework
            rfkill cfg80211'''.split()
# Explicit power/clock and firmware order beyond the ELF symbol dependencies.
START = '''zsmalloc zram mcupm fhctl sspm_v3 mtk_qos mtk_gpu_hal
           mtk_gpufreq_wrapper_legacy mtk_gpufreq_mt6789 mtk_gpu_qos
           thermal_interface ged mali_kbase_mt6789_a16w_jm
           scp hf_manager sensorhub'''.split()
SKIP = {
    'gt9886': 'alternate Goodix; HX uses x6833b-nvt in E2',
    'gt9896s': 'alternate Goodix; HX uses x6833b-nvt in E2',
    'gpueb': 'gpueb-support=0 on MT6789',
    'vcp': 'vcp-support=0 on MT6789',
    'mtk_scp_audio': 'snd_scp_audio disabled in E2 device tree',
    'fs3xxx_haptic': 'alternate actuator; device uses Awinic',
    'clk_disable_unused': 'avoid gating clocks during board bring-up',
    'mtk_pm_domain_disable_unused': 'avoid gating power domains during board bring-up',
    'snd_soc_rt5512': 'alternate amp; both live devices are FS15xx',
    'snd_soc_tfa98xx': 'alternate amp; both live devices are FS15xx',
    'richtek_spm_cls': 'RT5512 monitor; device uses FS15xx',
    'imgsensor_isp6s': 'sensor and power tables are not verified for X6833B',
    'camera_eeprom': 'camera calibration table is not verified for X6833B',
    'camera_dip_isp6s': 'E2 CMDQ helper requires callback storage before deferred MDP probing',
}
UNAVAILABLE = {'fpsgo', 'fair', 'aw862xx_haptic', 'transsion_resmonitor', 'transsion_tranlog',
               'tran_perf_util', 'pnpmgr', 'tran_fre', 'look_around', 'shrink_slabd', 'trans_sched'}


def require(value, message):
    if not value:
        raise ValueError(message)


def digest(p):
    with p.open('rb') as f:
        h = hashlib.sha256()
        while data := f.read(1024 * 1024):
            h.update(data)
    return h.hexdigest()


def check_image(image, bsp, expected_sha=IMAGE_SHA):
    """Compare each vmlinux export to the 12-byte PREL32 records in the boot Image."""
    require(digest(image) == expected_sha, 'wrong 6.12 boot kernel')
    raw = image.read_bytes()
    require(raw[56:60] == b'ARM\x64' and ('Linux version '+RELEASE+' ').encode() in raw, 'bad Image')
    config = gzip.decompress(raw[raw.index(b'IKCFG_ST') + 8:raw.index(b'IKCFG_ED')])
    require(config == (bsp / 'kernel.config').read_bytes(), 'kernel config mismatch')
    R['check_boot_config'](config.decode().splitlines())
    sym = bsp / 'vmlinux.symvers'
    records = [s.split() for s in sym.read_text().splitlines()]
    ordered = [pair for typ in ('EXPORT_SYMBOL', 'EXPORT_SYMBOL_GPL')
               for pair in sorted((a[1], int(a[0], 16)) for a in records if a[2:4] == ['vmlinux', typ])]
    require(len(ordered) == len(records) == 10531, 'unexpected vmlinux export count')
    crcs = b''.join(struct.pack('<I', c) for _, c in ordered)
    start = raw.find(crcs)
    require(start >= 12 * len(ordered) and raw.find(crcs, start + 1) == -1, 'kernel CRC table differs')
    names = start - 12 * len(ordered)
    for i, (name, _) in enumerate(ordered):
        field = names + i * 12 + 4
        offset = field + struct.unpack_from('<i', raw, field)[0]
        require(offset > 0 and raw.startswith(name.encode() + b'\0', offset), 'kernel symbol mismatch: '+name)
    return read_symvers(sym)


def info(path):
    with path.open('rb') as f:
        elf = ELFFile(f)
        require(elf['e_machine'] == 'EM_AARCH64' and elf['e_type'] == 'ET_REL' and
                elf.little_endian and elf.elfclass == 64, f'{path}: not an ARM64 KO')
        entries = elf.get_section_by_name('.modinfo').data().split(b'\0')
        result = {}
        for line in entries:
            if b'=' in line:
                name, value = line.split(b'=', 1)
                if name in (b'name', b'depends', b'vermagic', b'softdep', b'alias', b'firmware'):
                    result.setdefault(name.decode(), []).append(value.decode('utf-8').strip())
        result['module_bytes'] = elf.get_section_by_name('.gnu.linkonce.this_module').data_size
        return result


def module(path):
    md = info(path)
    require(md['name'] == [key(path.name)] and md['vermagic'] == [MAGIC] and len(md['depends']) == 1,
            f'{path}: unexpected module name, vermagic or dependency field')
    dep = tuple(key(s) for s in md['depends'][0].split(',') if s)
    return R['Module'](path, MAGIC, dep, tuple(md.get('alias', ())), tuple(md.get('firmware', ())),
                       tuple(md.get('softdep', ())))


def module_map(folder):
    paths = sorted(folder.glob('*.ko'))
    result = {key(p.name): p for p in paths}
    require(len(result) == len(paths), f'conflicting names in {folder}')
    return result


def order(roots, deps, early=()):
    done, active, sequence = set(early), set(), []

    def add(n):
        if n in done:
            return
        require(n not in active, f'module dependency cycle through {n}')
        require(n in deps, f'missing dependency: {n}')
        active.add(n)
        for d in deps[n]:
            add(d)
        active.remove(n)
        done.add(n)
        sequence.append(n)

    for root in roots:
        add(root)
    return sequence


def write_lines(path, lines):
    path.write_text(''.join(l + '\n' for l in lines))


def compact(src, dest, tight):
    # Never modify signed bytes. Preserve CRC symbols for independent ABI auditing.
    with src.open('rb') as f:
        f.seek(-len(SIGNATURE), 2)
        if f.read() == SIGNATURE:
            shutil.copyfile(src, dest)
            return True
    opts = ['--strip-debug']
    if tight:
        opts = ['--strip-unneeded', '-w', '--keep-symbol=__crc_*', '--keep-symbol=__this_module',
                '--keep-symbol=init_module', '--keep-symbol=cleanup_module', '--remove-section=.comment',
                '--remove-section=.llvm_addrsig', '--remove-section=.init.eh_frame']
    subprocess.run(['llvm-strip', *opts, '-o', dest, src], check=True)
    return False


def metadata(folder, load, late, modules, early, deps, soft):
    """Android libmodprobe reads transitive depmod paths in reverse order."""
    aliases, lines, softer = [], [], []
    for name in load + late:
        mod = modules[name]
        parents = order([name], deps, early)[:-1]
        paths = [BASE + modules[d].path.name for d in reversed(parents)]
        lines.append((BASE + mod.path.name + ': ' + ' '.join(paths)).rstrip())
        aliases.extend(f'alias {a} {name}' for a in mod.aliases)
        if soft[name]:
            softer.append(f'softdep {name} pre: ' + ' '.join(soft[name]))
    write_lines(folder/'modules.load', [modules[n].path.name for n in load])
    write_lines(folder/'modules.dep', lines)
    write_lines(folder/'modules.alias', aliases)
    write_lines(folder/'modules.softdep', softer)


def assemble(args):
    early_dir = args.target / 'recovery/lib/modules'
    early = module_map(early_dir)
    first = [key(x) for x in (early_dir/'modules.load').read_text().splitlines()]
    require(len(first) == len(early) == 107 and set(first) == early.keys(), 'expected E2 first stage')
    require('device_apc_common_legacy' in early and 'mtk_cmdq_drv_ext' in early, 'wrong CMDQ provider')
    stock = args.stock / 'lib/modules'
    inputs = module_map(stock)
    load5 = (stock/'modules.load').read_text().splitlines()
    require(load5 == R['read_list']('vendor_dlkm.load') and len(inputs) == 202, 'different stock set')
    running = set((args.stock/'running.modules').read_text().splitlines())
    require(inputs.keys() & running == {key(s) for s in load5} | set(LATE), 'unexpected active drivers')
    versions = check_image(args.target/'Image', args.bsp)
    for filename in ['vmlinux.symvers', 'kernel.config', 'kernel.release']:
        require(digest(args.bsp/filename) == digest(args.ci/filename), 'BSP mismatch: ' + filename)
    require((args.ci/'kernel.rev').read_text().strip() == 'fbdc83efa1875e1bc9a6de9a8e411978aaa12222', 'wrong CI build')
    sources = module_map(args.bsp/'modules')
    ci = module_map(args.ci/'modules')
    for n in (*LATE, 'ccci_md_all', 'mdp_drv_mt6789'):
        sources[n] = ci[n]
    local = module_map(args.local)
    require(local.keys() <= {'adsp', 'aw862xx_haptic', 'tran_perf_util'} and 'adsp' in local,
            'need the local legacy-compatible ADSP build')
    sources.update(local)
    sources.update(early)
    builtins = {key(Path(p).name) for p in (args.bsp/'modules.builtin').read_text().splitlines()}
    mappings, roots = {}, []
    for f in load5:
        name = key(f)
        target = key(REF['REPLACEMENTS'].get(Path(f).stem, Path(f).stem))
        if name in SKIP:
            mappings[name] = ('excluded', SKIP[name])
        elif target in early:
            mappings[name] = ('vendor_boot', early[target].name)
        elif target in builtins and target not in sources:
            mappings[name] = ('built-in', target)
        elif target in sources:
            mappings[name] = ('modules.load', sources[target].name)
            roots.append(target)
        else:
            require(name in UNAVAILABLE, 'unaccounted stock driver: ' + name)
            mappings[name] = ('unported', '-')
    selected = {}
    deps, soft = {}, {}

    def discover(n):
        if n in selected:
            return
        require(n in sources, 'no source for '+n)
        require(n not in ('device_apc_common', 'device_apc_mt6789', 'mediatek_drm_v1', 'mtk_mmc'),
                'conflicting E2 provider: ' + n)
        mod = selected[n] = module(sources[n])
        deps[n] = list(mod.depends)
        soft[n] = []
        if n not in early:
            for s in info(mod.path).get('softdep', []):
                require(s.startswith('pre:') and 'post:' not in s, 'unexpected softdep: '+s)
                for token in s[4:].split():
                    d = key(token)
                    deps[n].append(d)
                    if d not in early:
                        soft[n].append(d)
        for dep in deps[n]:
            discover(dep)

    preferred = [key(n) for n in BOARD + START] + roots
    for n in first + preferred + list(LATE):
        discover(n)
    require(order(first, deps) == first, 'E2 dependency order changed')
    load = order(preferred, deps, early)
    require(set(load).isdisjoint(LATE), 'late insmod driver in modules.load')
    require(order(LATE, deps, first+load) == list(LATE), 'missing runtime provider for service insmod')
    for n in LATE:
        require(set(deps[n]) & set(LATE) <= {'wmt_drv', 'wmt_chrdev_wifi'}, 'late trigger dependency: '+n)
    args.out.mkdir(parents=True, exist_ok=False)
    root = args.out / 'tree'
    output = root / 'lib/modules'
    output.mkdir(parents=True)
    (root/'etc').mkdir()
    for f in ['NOTICE.xml.gz', 'build.prop', 'fs_config_dirs', 'fs_config_files']:
        shutil.copyfile(args.stock/'etc'/f, root/'etc'/f)
    report = {'release': RELEASE, 'kernel_sha256': IMAGE_SHA, 'kernel_exports': len(versions),
              'stock_sha256': digest(args.stock/'vendor_dlkm_a.img'), 'stock_modules': len(inputs),
              'first_stage': len(first), 'load': len(load), 'service_insmod': len(LATE), 'modules': {}}
    for n in load + list(LATE):
        src = selected[n].path
        dest = output/src.name
        signed = compact(src, dest, args.compact)
        if signed:
            require(n == 'zram', 'unexpected signed module: '+n)
            verify_signatures([dest], (args.bsp/'module-cert.x509').read_bytes())
            report['zram_signer_matches_boot'] = digest(args.bsp/'module-cert.x509') == digest(args.target/'module-cert.x509')
        mod = module(dest)
        require(info(src) == info(dest), 'metadata changed during stripping: '+src.name)
        selected[n] = mod
        report['modules'][dest.name] = {'bytes': dest.stat().st_size, 'sha256': digest(dest),
            'origin': 'local' if n in local else 'ci' if src.parent == args.ci/'modules' else 'v2',
            'source_sha256': digest(src), 'firmware': list(mod.firmware),
            'early_deps': [d for d in deps[n] if d in early], 'dependencies': list(mod.depends)}
    ordered = [selected[n] for n in first+load+list(LATE)]
    R['check_board_bindings'](ordered)
    count, errors = check_versions(ordered, versions)
    require(not errors, f'{len(errors)} ABI errors:\n' + '\n'.join(errors[:25]))
    report['crc_checks'] = count
    metadata(output, load, list(LATE), selected, early, deps, soft)
    write_lines(args.out/'service.order', [selected[n].path.name for n in LATE])
    rows = ['stock\tactive\tstock_release\tstruct_module\tstatus\t6.12_or_reason']
    counts = Counter()
    for name, path in inputs.items():
        old = info(path)
        status, why = mappings.get(name, ('service' if name in LATE else 'inactive',
                                          selected[name].path.name if name in LATE else '-'))
        counts[status] += 1
        rows.append('\t'.join([path.name, str(int(name in running)), old['vermagic'][0].split()[0],
                               str(old['module_bytes']), status, why]))
    write_lines(args.out/'stock.tsv', rows)
    report['stock_accounting'] = dict(counts)
    report['file_blocks'] = sum((p.stat().st_size+4095)//4096 for p in root.rglob('*') if p.is_file())
    (args.out/'report.json').write_text(json.dumps(report, indent=2)+'\n')
    print(f'{len(first)} early + {len(load)} DLKM + {len(LATE)} rc; {count} symbol versions; '
          f'{report["file_blocks"]} blocks of 9074 before filesystem overhead; {dict(counts)}')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('target', 'stock', 'bsp', 'ci', 'local', 'out'):
        parser.add_argument('--'+name, type=Path, required=True)
    parser.add_argument('--compact', action='store_true')
    assemble(parser.parse_args())
