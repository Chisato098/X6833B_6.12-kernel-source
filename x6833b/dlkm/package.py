#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Package TEST9 RAM tests; no updater or partition writer."""
import argparse
from collections import Counter, defaultdict
import gzip
import json
from pathlib import Path
import re
import runpy
import subprocess
import tempfile
import zipfile

from elftools.elf.elffile import ELFFile
from load import analyze
from pair import HERE, IMAGE_SHA, VENDOR_SHA, require, sha
from wrap import CAPACITY

DEVICE = HERE / 'device'
DLKM = runpy.run_path(str(HERE.parent / 'make-dlkm.py'))
UJI = runpy.run_path(str(DEVICE / 'uji.py'))
IMAGE = '784a179826bbbc0e11e5f71d221f1f307a41d1c0ceb31d0eca1418af43aea3cf'
VCU = 'f78f3c6d5db3d5ec79c51053da7d5be4893eb08f7e8f86eccbb3fdae3c4eb838'
GROUPS = ('vendor_boot', 'vendor_dlkm', 'insmod', 'optional')
LIBRARIES = ('mii', 'trancam_driver_elapsedtime', 'mtk-vcodec-common',
             'mtk_cm_ipi_legacy_v1', 'mtk_cm_mgr_legacy_v1')
FIRMWARE_FAILURES = set('''scp.ko mtk-vow.ko mtk-scp-vow.ko ccci_fsm_scp.ko
mtk-scp-audiocommon.ko snd-soc-mtk-scp-ultra.ko snd-soc-mt6789-afe.ko mt6789-mt6366.ko
mtk-lpm-plat-v1-legacy.ko sensorhub.ko'''.split())


def expected_dependencies(folder):
    """Predict toolbox -D from Android's reversed direct dependency lists."""
    soft = defaultdict(list)
    for line in (folder / 'modules.softdep').read_text().splitlines():
        kind, key, when, *deps = line.split()
        require(kind == 'softdep' and when == 'pre:' and deps, 'unexpected soft dependency')
        soft[key].extend(deps)
    hard = {}
    for line in (folder / 'modules.dep').read_text().splitlines():
        path, deps = line.split(':')
        name = Path(path).name
        require(name not in hard and path == '/vendor_dlkm/lib/modules/' + name, 'unexpected hard dependency')
        hard[name] = deps.split()[::-1] + [path]
    require(set(hard) == {p.name for p in folder.glob('*.ko')}, 'incorrect modules.dep inventory')
    lines = []
    for name in sorted(hard):
        pre = soft[name[:-3].replace('-', '_')]
        lines.extend([f'Dependencies for {name}:', 'Soft pre-dependencies:', '\n'.join(pre),
                      'Hard dependencies:', *hard[name], 'Soft post-dependencies:', ''])
    return ('\n'.join(lines) + '\n').encode('ascii')


def check_libraries(folder, probe):
    entries = re.findall(r'\{ "([\w.-]+\.ko)", "(\w+)", "([a-f0-9]{40})" \}', probe)
    require([f for f, _, _ in entries] == [n + '.ko' for n in LIBRARIES], 'different load test set')
    for filename, name, build_id in entries:
        with (folder / filename).open('rb') as stream:
            elf = ELFFile(stream)
            fields = elf.get_section_by_name('.modinfo').data().split(b'\0')
            symbols = {s.name for s in elf.get_section_by_name('.symtab').iter_symbols()}
            require(('name=' + name).encode() in fields and
                    elf.get_section_by_name('.note.gnu.build-id').data()[16:].hex() == build_id and
                    not any(f.startswith(b'alias=') for f in fields) and
                    not {'init_module', 'cleanup_module'} & symbols and
                    not any(elf.get_section_by_name(s) for s in ('.init.text', '.exit.text', '.ctors',
                                                                 '.init_array', '.rela.gnu.linkonce.this_module')),
                    f'unexpected entry point, binding or identity in {filename}')


def inventory(stage, manifest):
    rows = json.loads((stage / 'candidates.json').read_text())['stock']
    stock = {}
    for group in ('load', 'insmod', 'optional'):
        for old, target in rows['vendor_dlkm.' + group].items():
            require(stock.setdefault(old, target) == target, 'conflicting stock mapping')
    counts = Counter()
    text = 'stock\ttarget_6.12\ttahap\tQEMU_TEST9\n'
    for old, target in sorted(stock.items()):
        group = next((k for k in (*GROUPS, 'held') if target in manifest[k]), target)
        result = 'gagal' if target in FIRMWARE_FAILURES else 'dimuat' if group in GROUPS else '-'
        counts[group] += 1
        text += f'{old}\t{target}\t{group}\t{result}\n'
    require(counts == dict(vendor_boot=38, vendor_dlkm=128, insmod=8, optional=14, held=7,
                           unresolved=5, **{'built-in': 2}), 'recheck TEST2 stock counts')
    return text


def assemble(stage, verified, dest):
    files = DLKM['validate_source'](stage)
    manifest = json.loads((stage / 'stages.json').read_text())
    image = (verified / 'vendor_dlkm.img').read_bytes()
    avb = json.loads((verified / 'verified.json').read_text())
    require(sha(image) == avb['sha256'] == IMAGE and len(image) == CAPACITY
            and manifest['vendor_boot_sha256'] == VENDOR_SHA and
            [len(manifest[k]) for k in ('vendor_boot', 'vendor_dlkm', 'insmod', 'optional')] ==
            [186, 136, 8, 14] and len(files) == 162 and files['mtk-vcu.ko'] == VCU
            and manifest['symbol_versions'] == 19533 and avb['authorized_by_rom'] is False
            and avb['local_footer'] == 'NONE', 'unexpected TEST2 image or inventory')
    dest.mkdir()
    for name in ('BACA-DULU.txt', 'uji.py'):
        (dest / name).write_bytes((DEVICE / name).read_bytes())
    # Only the RAM directory on the test device needs the uncompressed contents.
    (dest / 'modul.ram.gz').write_bytes(gzip.compress(image, compresslevel=9, mtime=0))
    (dest / 'payload.sha256').write_text(''.join(f'{h}  {n}\n' for n, h in sorted(files.items())))
    (dest / 'early.load').write_text(''.join(n + '\n' for n in manifest['vendor_boot']))
    (dest / 'inventaris.tsv').write_text(inventory(stage, manifest), encoding='ascii')
    (dest / 'verified.json').write_bytes((verified / 'verified.json').read_bytes())
    late = stage / 'vendor_dlkm/lib/modules'
    probe = (DEVICE / 'probe.c').read_text()
    require(sha(expected_dependencies(late)) in probe and sha((dest / 'payload.sha256').read_bytes()) in probe,
            'probe and package disagree on dependency order or content')
    check_libraries(late, probe)
    subprocess.run(['aarch64-linux-gnu-gcc', '-static', '-Os', '-Wall', '-Wextra', '-Werror',
                    '-Wl,--build-id=sha1', '-s', '-DDLKM_PROBE', f'-DDLKM_FILES={len(files)}',
                    '-o', dest / 'probe', HERE / 'fscheck.c', DEVICE / 'probe.c'], check=True)
    for f in (DEVICE / 'probe.c', HERE / 'fscheck.c'):
        (dest / f.name).write_bytes(f.read_bytes())
    integration = (HERE / 'check/cek.sh').read_text().replace('X6833B-DLKM-CHECK1', 'X6833B-DLKM-TEST2-RAM')
    ready = integration + '\n' + (DEVICE / 'ready.sh').read_text()
    test = ready + '\n' + (DEVICE / 'uji.sh').read_text()
    test = test.replace('@IMAGE@', IMAGE)
    for tag, name in [('PROBE', 'probe'), ('PAYLOAD', 'payload.sha256'), ('GZIP', 'modul.ram.gz'),
                      ('EARLY', 'early.load')]:
        require(test.count('@' + tag + '@') >= 1, 'missing probe hash tag')
        test = test.replace('@' + tag + '@', sha((dest / name).read_bytes()))
    require(not re.search(r'@[A-Z]+@', test), 'unresolved probe hash tag')
    for name, data in (('ready.sh', ready), ('uji.sh', test)):
        (dest / name).write_text(data, encoding='ascii')
        subprocess.run(['sh', '-n', dest / name], check=True)
    sums = ''.join(f'{sha(f.read_bytes())}  {f.name}\n' for f in sorted(dest.iterdir()))
    (dest / 'SHA256SUMS').write_text(sums)
    UJI['validate'](dest)


def publish(folder, log, stage, load_log, output):
    UJI['validate'](folder)
    manifest = json.loads((stage / 'stages.json').read_text())
    load_inputs = json.loads(load_log.with_suffix('.inputs.json').read_text())
    loaded = load_log.read_text(errors='replace')
    require(load_inputs['kernel'] == IMAGE_SHA and load_inputs['inputs']['test.erofs'] == IMAGE
            and sha(gzip.decompress((folder / 'modul.ram.gz').read_bytes())) == IMAGE
            and manifest['sha256']['vendor_dlkm/lib/modules/mtk-vcu.ko'] == VCU
            and 'X6833B-LAB-OK' in loaded and 'X6833B-LAB-FAIL' not in loaded,
            'test the complete wrapped image on the matching kernel')
    groups = {key: manifest[key] for key in GROUPS}
    results = analyze(loaded, groups)
    require(set(results['vendor_dlkm']['failures']) == FIRMWARE_FAILURES and
            [results[key]['loaded'] for key in GROUPS] == [186, 126, 8, 14] and
            (folder / 'inventaris.tsv').read_text() == inventory(stage, manifest),
            'check the QEMU results against the published inventory')
    inputs = json.loads(log.with_suffix('.inputs.json').read_text())
    text = log.read_text(errors='replace')
    require('X6833B-LAB-OK' in text and 'X6833B-LAB-FAIL' not in text and
            text.count('status=DLKM_TEST2_FS_OK') == 1 and 'NEGATIVE-PASS' in text and
            text.count('status=DLKM_TEST2_MODUL_OK') == 1 and 'MODULE-SET-UNCHANGED' in text and
            '\nmodprobe=toolbox\n' in text and '\nmodprobe=toolbox_ramdisk\n' in text and
            text.count('INDEX-PASS 158 modprobe -D') == 2 and 'STOP=' not in text and
            text.count('PAYLOAD-PASS 162 SHA256') == 2 and text.count('early_live=186/186') == 2 and
            text.count('MODULES-PASS 5 loaded and removed') == 1 and
            inputs['kernel'] == IMAGE_SHA, 'pass the recovery shell guest test first')
    for name in UJI['SEND'] + ('ready.sh',):
        require(inputs['inputs'][name] == sha((folder / name).read_bytes()), f'untested input: {name}')
    for name in manifest['vendor_boot']:
        path = 'lib/modules/' + name
        require(inputs['inputs'][path] == load_inputs['inputs'][path] == manifest['sha256']['vendor_boot/' + path],
                f'unexpected early module: {name}')
    for name in ('uji.py', 'BACA-DULU.txt', 'probe.c'):
        require((folder / name).read_bytes() == (DEVICE / name).read_bytes(), f'changed {name}')
    require({f.name for f in folder.iterdir()} == set(UJI['SEND']) | {
        'SHA256SUMS', 'uji.py', 'ready.sh', 'BACA-DULU.txt', 'verified.json', 'fscheck.c', 'probe.c',
        'inventaris.tsv'},
        'unexpected entries in device package')
    with zipfile.ZipFile(output, 'x') as archive:
        for src in sorted(folder.iterdir()):
            data = zipfile.ZipInfo(src.name, (2026, 12, 30, 15, 0, 0))
            data.compress_type = zipfile.ZIP_DEFLATED
            data.external_attr = 0o100644 << 16
            archive.writestr(data, src.read_bytes())
    with zipfile.ZipFile(output) as archive, tempfile.TemporaryDirectory(dir=output.parent) as tmp:
        require(not archive.testzip(), 'bad zip')
        archive.extractall(tmp)
        UJI['validate'](Path(tmp))
        require(all((Path(tmp) / f.name).read_bytes() == f.read_bytes() for f in folder.iterdir()),
                'zip changed a payload')
    digest = sha(output.read_bytes())
    print(output.name, output.stat().st_size, digest)
    with output.with_suffix('.zip.sha256').open('x') as fp:
        fp.write(f'{digest}  {output.name}\n')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    modes = parser.add_subparsers(dest='mode', required=True)
    for task, names in [(assemble, 'stage verified dest'), (publish, 'folder log stage load_log output')]:
        sub = modes.add_parser(task.__name__)
        for arg in names.split():
            sub.add_argument(arg, type=Path)
        sub.set_defaults(task=task)
    args = vars(parser.parse_args())
    args.pop('mode')
    args.pop('task')(**args)
