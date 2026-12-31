#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Reconcile the stock vendor_dlkm requests with the pinned first stage and BSP."""
import argparse
from collections import Counter
import gzip
import json
from pathlib import Path
import shutil
import subprocess
import tempfile

from elftools.elf.elffile import ELFFile
from baseline import checked
from build import BOARD_PROVIDERS, HERE, LOCAL_INPUTS, VCU_PROVIDERS, board_sources, digest, image_btf
import codec_lab
from display_image import AFBC_RELEASES, RELEASES, TEST13, TEST15, identity
import gpu_lab
from pair import CERT_SHA, IMAGE_SHA, SYM_SHA, recovery_files, require, sha
import ports
from test9_stage import (ANDROID, DLKM, REPORT, SIGNATURE, check_versions, norm, read_symvers,
                         verify_signatures)

BOARD = set('audio_ipi mtk-scp-audiocommon mtk-scp-audio fair fs3xxx_haptic look_around shrink_slabd trans_sched vcp'.split())
PERF = {'fpsgo', 'pnpmgr', 'tran_fre', 'mtk_fpsgo_v3'}
STORAGE = {'dev_gc', 'defrag_gc_ko'}
GPU = {'sspm': gpu_lab.SSPM, 'mali': gpu_lab.MALI}
VIDEO = {'vcu': {codec_lab.VCU}, 'codec': set(codec_lab.REFS)}
REPEATED = {'fpsgo.ko', 'tran_fre.ko'}
BUILTIN = {'lzo.ko', 'lzo-rle.ko'}
GROUPS = ('vendor_boot', 'vendor_dlkm', 'insmod', 'optional')


def check_sources(data, folder, mode):
    src = HERE.parent.parent
    if mode == 'board':
        sources = {n: HERE / n for n in LOCAL_INPUTS}
        sources.update(board_sources(src))
        providers = ['transsion_tranlog', *BOARD_PROVIDERS]
    elif mode == 'vcu':
        base = src / 'kernel_device_modules-6.12/drivers/media/platform/mtk-vcu'
        sources = {n: base / n for n in ('mtk_vcu.c', 'mtk_vcodec_mem.c', 'mtk_vcu.h', 'mtk_vcodec_mem.h')}
        sources['Kbuild'] = HERE / 'vcu/Kbuild'
        providers = VCU_PROVIDERS
    elif mode == 'codec':
        sources, providers, _ = codec_lab.prepare(src, folder, 'target')
    else:
        with tempfile.TemporaryDirectory() as tmp:
            builder = gpu_lab if mode in GPU else ports
            sources, providers, _ = builder.prepare(src, Path(tmp), mode)
            if mode in ('perf', 'mali'):
                require(digest(Path(tmp) / 'ddk.mk') == digest(folder / 'ddk.mk'), 'changed build rules: ' + mode)
    require(set(providers) == data['providers'].keys() and
            data['sources'] == {key: digest(path) for key, path in sources.items()} and
            all(digest(folder / key) == h for key, h in data['sources'].items()),
            'stale sources or provider set: ' + mode)


def production(bundle, folder, mode, btf, release):
    """Only select deployment objects from an exact, production-mode build."""
    data = json.loads((folder / 'build.json').read_text())
    if mode in VIDEO:
        require(data.get(mode) == 'target', 'only production video builds may be staged')
        keys = {Path(n).stem for n in VIDEO[mode]}
        group = mode
    else:
        keys = {GPU[mode]} if mode in GPU else {'board': BOARD, 'perf': PERF, 'gc': STORAGE}[mode]
        group = data.get('gpu') if mode in GPU else data.get('ports', 'board')
    expected = keys | ({'aw862xx_haptic', 'mtk_gpueb', 'scp'} if mode == 'board' else set())
    require(group == mode and data['release'] == release and
            data['image'] == IMAGE_SHA and data['kernel_symvers'] == SYM_SHA and
            data['base_btf'] == btf and set(data['modules']) == {n + '.ko' for n in expected} and
            data['modules'].keys() == data['split_btf'].keys(), 'unexpected ' + mode + ' build')
    check_sources(data, folder, mode)
    for name, h in data['modules'].items():
        path = folder / name
        require(not path.is_symlink() and digest(path) == h, 'changed build: ' + name)
    for name, h in data['providers'].items():
        require(digest(bundle / 'modules' / (name + '.ko')) == h, 'changed provider: ' + name)
    if mode == 'board':
        require(data['tinysys'] == ports.verify_providers(bundle, folder), 'unexpected SCP/audio base')
    elif mode in GPU:
        require(data['contract'] == gpu_lab.verify(bundle, folder, mode), 'wrong GPU contract: ' + mode)
    elif mode == 'vcu':
        require(data['reference'] == codec_lab.verify_transport(bundle, folder, 'target')['reference'],
                'unexpected transport reference')
    elif mode == 'codec':
        require(data['contract'] == codec_lab.verify(bundle, folder, 'target') and
                all({'x6833b_copy_caps', f'vcu_{side}_query_cap', f'vcu_{side}_ipi_handler'} <=
                    set(data['contract'][f'mtk-vcodec-{side}.ko']['changed']) for side in ('dec', 'enc')),
                'wrong codec build or missing V753 replies')
    else:
        require(data['contract'] == ports.verify(bundle, folder, mode), 'wrong contract for ' + mode)
    return {n: (folder / n, data['split_btf'][n]) for n in data['modules'] if Path(n).stem in keys}


def stock_map(report, builtin):
    rows, unique = {}, {}
    missing = {n + '.ko' for n in PERF | STORAGE} - {ports.CORE}
    for kind, entries in ANDROID['VERIFY']['stock_lists']().items():
        if not kind.startswith('vendor_dlkm.'):
            continue
        group = report['stock'][kind]
        require(list(group) == entries, 'stock order changed: ' + kind)
        rows[kind] = {}
        for name, target in group.items():
            if target == 'unresolved':
                require(name in missing, 'unexpected unresolved driver: ' + name)
                target = name
            if target == 'built-in':
                require(name in BUILTIN and name in builtin, 'missing built-in: ' + name)
            if kind == 'vendor_dlkm.insmod':
                require(target == name, 'init needs the exact filename: ' + name)
            require(unique.setdefault(name, target) == target, 'conflicting stock request: ' + name)
            rows[kind][name] = target
    require(len(unique) == 202 and len(set(unique.values())) == 201 and
            {n for n, v in unique.items() if v == 'built-in'} == BUILTIN and
            rows['vendor_dlkm.insmod'].keys() & rows['vendor_dlkm.load'].keys() == REPEATED,
            'review the 202 stock requests')
    return rows, unique


def layout(mods, base, rows):
    early = list(map(norm, base['vendor_boot']))
    roots = [norm(n) for n in rows['vendor_dlkm.load'].values() if n != 'built-in']
    # Two clock/power helpers moved from stock vendor_boot in the TEST2 plan.
    previous = ['mtk_swpm_perf_arm_pmu_legacy', 'vcp_status']
    automatic = ANDROID['ordered'](mods, previous + roots, early)
    rc = [norm(n) for n in rows['vendor_dlkm.insmod'] if n not in REPEATED]
    optional = ANDROID['ordered'](mods, map(norm, rows['vendor_dlkm.optional'].values()),
                                  early + automatic + rc)
    deferred = ANDROID['validate_rc'](mods, rc, early + automatic)
    require(deferred == {'bt_drv_connac1x': ['wmt_drv']}, 'review vendor.connsys.driver.ready=no')
    result = {g: [mods[n].path.name for n in group]
              for g, group in zip(GROUPS, (early, automatic, rc, optional))}
    require(list(map(len, result.values())) == [186, 146, 10, 14] and
            set(early + automatic + rc + optional) == mods.keys() and len(mods) == 356,
            'unexpected release inventory')
    for g in GROUPS:
        order = ports.transport_first(base[g]) if g == 'vendor_dlkm' else base[g]
        require([n for n in result[g] if n in base[g]] == order, 'reordered TEST2: ' + g)
    return result


def stock_aliases(stock, late, keys):
    # Android matches the literal request with fnmatch before resolving the
    # canonical module name. Aliases cannot point across SwitchRoot.
    aliases = {}
    for name, target in stock.items():
        if target not in late or name == target:
            continue
        require(norm(name) not in keys, 'would shadow existing module: ' + name)
        for key in sorted({name, name[:-3], norm(name), norm(name) + '.ko'}):
            require(aliases.setdefault(key, norm(target)) == norm(target), 'ambiguous alias: ' + key)
    return aliases


def coverage(stock, groups):
    inventory = {}
    for n, target in stock.items():
        matches = [g for g in GROUPS if target in groups[g]]
        if target == 'built-in':
            matches.append('built-in')
        require(len(matches) == 1, 'unassigned or duplicated: ' + n)
        inventory[n] = {'provider': target, 'stage': matches[0]}
    counts = Counter(v['stage'] for v in inventory.values())
    require(counts == dict(vendor_boot=38, vendor_dlkm=138, insmod=10, optional=14, **{'built-in': 2}),
            'changed stock mapping: ' + str(counts))
    return inventory


def build(baseline, vendor_boot, bundle, board, perf, gc, output, strip, gpu=None, video=None):
    require(not output.exists() and not output.is_symlink(), 'use a new staging directory')
    base, report = checked(baseline)
    DLKM['validate_source'](baseline)
    image = gzip.decompress((bundle / 'Image.gz').read_bytes())
    cert = (bundle / 'module-cert.x509').read_bytes()
    require(sha(image) == IMAGE_SHA and digest(bundle / 'vmlinux.symvers') == SYM_SHA and
            sha(cert) == CERT_SHA and (bundle / 'kernel.release').read_text().strip() == base['release'],
            'incorrect kernel bundle')
    btf = sha(image_btf(image))
    vendor = vendor_boot.read_bytes()
    targets = RELEASES.get(sha(vendor))
    require(targets, 'unexpected vendor_boot release')
    require(sha(vendor) == TEST13 or gpu is not None, 'need both production GPU builds')
    files, platform = recovery_files(vendor)
    require(platform == base['platform'] and targets.keys() <= set(base['vendor_boot']) and
            files['modules.load'] == files['modules.load.recovery'] and
            files['modules.load'].decode().splitlines() == base['vendor_boot'] and
            files['modules.builtin'] == (bundle / 'modules.builtin').read_bytes(), 'changed early providers')
    rows, stock = stock_map(report, {Path(n).name for n in files['modules.builtin'].decode().splitlines()})
    new = {}
    for mode, directory in [('board', board), ('perf', perf), ('gc', gc)]:
        new.update(production(bundle, directory, mode, btf, base['release']))
    if gpu is not None:
        require(len(gpu) == len(GPU), 'provide both MT6789 SSPM and hardware Mali builds')
        for mode, directory in zip(GPU, gpu):
            new.update(production(bundle, directory, mode, btf, base['release']))
    if video is not None:
        require(sha(vendor) in (TEST15, *AFBC_RELEASES) and len(video) == len(VIDEO),
                'use TEST15 or a verified AFBC release with VCU and both codecs')
        for mode, directory in zip(VIDEO, video):
            new.update(production(bundle, directory, mode, btf, base['release']))
    with tempfile.TemporaryDirectory(dir=output.parent) as tmp:
        root = Path(tmp) / 'stage'
        early, late = (root / n / 'lib/modules' for n in GROUPS[:2])
        early.mkdir(parents=True)
        late.mkdir(parents=True)
        for n in base['vendor_boot']:
            expect = targets.get(n, base['sha256']['vendor_boot/lib/modules/' + n])
            require(sha(files[n]) == expect, 'wrong early provider: ' + n)
            (early / n).write_bytes(files[n])
        for group in GROUPS[1:]:
            for n in base[group]:
                if n not in new:
                    shutil.copyfile(baseline / DLKM['PREFIX'] / n, late / n)
        for n, (source, split) in new.items():
            require(not (late / n).exists() and not (early / n).exists(), 'duplicate: ' + n)
            subprocess.run([strip, '--strip-debug', '-o', late / n, source], check=True)
            with (late / n).open('rb') as stream:
                elf = ELFFile(stream)
                require(sha(elf.get_section_by_name('.BTF').data()) == split and
                        not elf.get_section_by_name('.debug_info'), 'BTF/strip mismatch: ' + n)
        if gpu:
            for mode in GPU:
                gpu_lab.verify(bundle, late, mode)
        mods = {norm(p.name): REPORT['read_module'](p) for d in (early, late) for p in d.glob('*.ko')}
        require(all(mods.values()) and len({m.vermagic for m in mods.values()}) == 1,
                'module name or release mismatch')
        result = layout(mods, base, rows)
        inventory = coverage(stock, result)
        names = sum((result[g] for g in GROUPS[1:]), [])
        selected = [mods[norm(n)] for n in result['vendor_boot'] + names]
        signed = [m.path for m in selected if m.path.read_bytes().endswith(SIGNATURE)]
        require(signed == [early / 'zram.ko'], 'unexpected signatures')
        verify_signatures(signed, cert)
        REPORT['check_board_bindings'](selected)
        count, errors = check_versions(selected, read_symvers(bundle / 'vmlinux.symvers'))
        expected = 20214 if video else 20211 if gpu else 20202
        require(not errors and count == expected, f'review {count} versions: {errors[:10]}')
        metadata, external, skipped = ANDROID['metadata'](
            mods, list(map(norm, names)), list(map(norm, result['vendor_dlkm'])),
            '/vendor_dlkm/lib/modules', list(map(norm, result['vendor_boot'])))
        aliases = stock_aliases(stock, names, mods)
        metadata['modules.alias'].extend(f'alias {k} {v}' for k, v in aliases.items())
        for name, lines in metadata.items():
            (late / name).write_text(''.join(row + '\n' for row in lines))
        for path in late.iterdir():
            path.chmod(0o644)
        result.update(release=base['release'], vendor_boot_sha256=sha(vendor), platform=platform,
                      display={n: identity(files[n]) for n in targets},
                      symbol_versions=count, early_dependencies=external, unrepresentable_aliases=skipped,
                      declared_firmware={m.path.name: m.firmware for m in selected if m.firmware},
                      stock=inventory, stock_aliases=aliases, split_btf={n: v[1] for n, v in new.items()},
                      sha256={str(p.relative_to(root)): digest(p) for d in (early, late) for p in sorted(d.iterdir())})
        (root / 'stages.json').write_text(json.dumps(result, indent=2) + '\n')
        (root / 'candidates.json').write_text(json.dumps({'release': base['release'], 'stock': rows}, indent=2) + '\n')
        require(len(DLKM['validate_source'](root)) == 174, 'wrong number of EROFS files')
        root.rename(output)
        print('202 stock requests:', dict(Counter(v['stage'] for v in inventory.values())))
        print('186 early, 170 late including eight helpers;', count, 'versions;', len(aliases), 'legacy aliases')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for key in 'baseline vendor_boot bundle board perf gc output'.split():
        parser.add_argument(key, type=Path)
    parser.add_argument('--strip', default='llvm-strip')
    parser.add_argument('--gpu', type=Path, nargs=2, metavar=('SSPM', 'MALI'),
                        help='replace the two BSP modules with the X6833B production builds')
    parser.add_argument('--video', type=Path, nargs=2, metavar=('VCU', 'CODEC'),
                        help='stage the experimental V753 transport and both matching codecs together')
    build(**vars(parser.parse_args()))
