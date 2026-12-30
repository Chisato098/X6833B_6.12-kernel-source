#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Load one exact remaining17 closure in diskless QEMU; grouped RAM-provider tests.

This is joint module-load/ABI and selected real-driver fault-test evidence, NOT proof
of complete stock feature equivalence, real charging, firmware or phone safety.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import runpy
import shutil
import subprocess
import sys


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def clean_log(text):
    # Android toybox dmesg colors the kernel ring, including a trailing reset
    # immediately before the following shell marker. Strip terminal CSI only;
    # preserve every diagnostic/line and retain the raw log hash in the receipt.
    return re.sub(r'\x1b\[[0-?]*[ -/]*[@-~]', '', text)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('label')
    parser.add_argument('batch', type=Path)
    parser.add_argument('autok_fixture', type=Path)
    parser.add_argument('--class-fixture', type=Path)
    parser.add_argument('--mmc-provider', type=Path)
    parser.add_argument('--fingerprint-candidate', type=Path)
    parser.add_argument('--fingerprint-fixture', type=Path)
    parser.add_argument('--fingerprint-client', type=Path)
    parser.add_argument('--charger-framework-candidate', type=Path)
    parser.add_argument('--ovp-fixture', type=Path)
    parser.add_argument('--focus-fingerprint', action='store_true',
                        help='retain the whole module closure but do not repeat completed AutoK/class API loops')
    parser.add_argument('--lab', type=Path, default=os.environ.get('LAB'))
    args = parser.parse_args()
    if args.focus_fingerprint and not args.fingerprint_fixture:
        parser.error('--focus-fingerprint requires the fingerprint fixture/client')
    if not args.lab or not re.fullmatch(r'[A-Za-z0-9_+-]+', args.label):
        parser.error('new simple label and LAB required')
    lab = args.lab.resolve(strict=True)
    src = Path(__file__).resolve().parents[2]
    sys.path.insert(0, str(src / 'x6833b'))
    from module_abi import check_versions, module_export_records, read_symvers
    report = runpy.run_path(str(src / 'x6833b/report-bsp.py'))
    batch = args.batch.resolve(strict=True)
    result = json.loads((batch / 'result.json').read_text())
    assert result['built'] == 17 and not result['build_failed'] and not result['support_build_failed']
    bsp = lab / 'work/x6833b-v3b/bsp'
    inventory = report['inventory']([bsp / 'modules'])
    candidates = []
    for row in [*result['modules'].values(), *result['support_builds'].values()]:
        assert row['status'] == 'built'
        for relative, digest in row['source_sha256'].items():
            assert sha(batch / relative if relative.startswith('generated/') else src / relative) == digest, relative
        out = batch / row['stock_module'].removesuffix('.ko')
        for name, digest in row['produced_modules'].items():
            path = out / name
            assert sha(path) == digest
            module = report['read_module'](path)
            assert module is not None
            key = report['module_name'](name)
            # Explicit disposable runtime override, never a BSP/stage edit.
            inventory[key] = [module]
            if row in result['modules'].values():
                candidates.append(key)
    assert len(candidates) == len(set(candidates)) == 17
    fingerprint_override = None
    if args.fingerprint_candidate:
        fp = args.fingerprint_candidate.resolve(strict=True)
        fb = json.loads(fp.with_name('build.json').read_text())
        assert fb['module_sha256'][fp.name] == sha(fp) and fp.name == 'tran_fp.ko'
        for name, digest in fb['source_sha256'].items():
            source = (src / 'kernel_device_modules-6.12/drivers/gpu/drm/mediatek/mediatek_v2' / name
                      if name == 'mtk_disp_notify.h' else
                      src / 'kernel_device_modules-6.12/drivers/input/fingerprint/tran_stock' / name)
            assert sha(source) == digest
        previous = report['module_name'](next(iter(result['modules']['tran_fp.ko']['produced_modules'])))
        candidates.remove(previous)
        inventory.pop(previous, None)
        inventory['tran_fp'] = [report['read_module'](fp)]
        candidates.append('tran_fp')
        fingerprint_override = {'sha256': sha(fp), 'source_sha256': fb['source_sha256'],
                                'purpose': 'Explicit un-staged V908 candidate override; not stock equivalence'}
    for provider in ('adapter_class', 'mtk_charger_algorithm_class'):
        assert module_export_records(bsp / 'modules' / (provider + '.ko')) == module_export_records(
            batch / ('support-' + provider) / (provider + '.ko'))
    magic = report['read_module'](batch / 'fair/fair.ko').vermagic
    roots = list(candidates)
    if bool(args.charger_framework_candidate) != bool(args.ovp_fixture):
        parser.error('--charger-framework-candidate and --ovp-fixture must be paired')
    if args.charger_framework_candidate:
        framework = args.charger_framework_candidate.resolve(strict=True)
        build = json.loads(framework.with_name('build.json').read_text())
        assert framework.name == 'mtk_charger_framework.ko'
        assert build['module_sha256'][framework.name] == sha(framework)
        assert module_export_records(bsp / 'modules' / framework.name) == module_export_records(framework)
        power = src / 'kernel_device_modules-6.12/drivers/power/supply'
        for name, digest in build['source_sha256'].items():
            assert sha(power / name) == digest, name
        inventory['mtk_charger_framework'] = [report['read_module'](framework)]
        roots.append('mtk_charger_framework')
    if args.mmc_provider:
        provider = args.mmc_provider.resolve(strict=True)
        pb = json.loads(provider.with_name('build.json').read_text())
        assert pb['module_sha256'][provider.name] == sha(provider)
        assert pb['provider_sha256']['mtk-mmc-autok.ko'] == sha(batch / 'mtk-mmc-autok/mtk-mmc-autok.ko')
        assert '-DX6833B_AUTOK_CANDIDATE' in pb['kcflags'].split()
        for name, digest in pb['source_sha256'].items():
            assert sha(src / 'kernel_device_modules-6.12/drivers/mmc/host' / name) == digest, name
        inventory['mtk_mmc'] = [report['read_module'](provider)]
        roots.append('mtk_mmc')
    order, errors = report['dependency_order'](roots, inventory, magic, 'remaining17 combined')
    assert not errors, errors
    selected = [report['choose_module'](n, inventory, magic) for n in order]
    fixture = args.autok_fixture.resolve(strict=True)
    fb = json.loads(fixture.with_name('build.json').read_text())
    assert sha(fixture) == fb['module_sha256'][fixture.name]
    assert fb['provider_sha256']['mtk-mmc-autok.ko'] == sha(batch / 'mtk-mmc-autok/mtk-mmc-autok.ko')
    fixtures = [fixture]
    if args.class_fixture:
        cf = args.class_fixture.resolve(strict=True)
        cb = json.loads(cf.with_name('build.json').read_text())
        assert cb['module_sha256'][cf.name] == sha(cf)
        chosen = {m.path.name: sha(m.path) for m in selected}
        assert all(chosen.get(n) == h for n, h in cb['provider_sha256'].items())
        fixtures.append(cf)
    if bool(args.fingerprint_fixture) != bool(args.fingerprint_client):
        parser.error('--fingerprint-fixture and --fingerprint-client must be paired')
    if args.fingerprint_fixture:
        fp_fixture = args.fingerprint_fixture.resolve(strict=True)
        receipt = json.loads(fp_fixture.with_name('build.json').read_text())
        assert receipt['module_sha256'][fp_fixture.name] == sha(fp_fixture)
        assert receipt['source_sha256']['stock-fingerprint-fixture.c'] == sha(Path(__file__).with_name('stock-fingerprint-fixture.c'))
        display = src / 'kernel_device_modules-6.12/drivers/gpu/drm/mediatek/mediatek_v2/mtk_disp_notify.h'
        assert receipt['source_sha256']['mtk_disp_notify.h'] == sha(display)
        client = args.fingerprint_client.resolve(strict=True)
        client_receipt = json.loads(client.with_name('client-build.json').read_text())
        assert client_receipt['client_sha256'] == sha(client)
        assert set(client_receipt['source_sha256']) == {
            'x6833b/tests/stock-fingerprint-io.c',
            'kernel_device_modules-6.12/drivers/input/fingerprint/tran_stock/tran_fp_ioctl.h'}
        for relative, digest in client_receipt['source_sha256'].items():
            assert sha(src / relative) == digest
        fixtures.append(fp_fixture)
    if args.ovp_fixture:
        ovp_fixture = args.ovp_fixture.resolve(strict=True)
        receipt = json.loads(ovp_fixture.with_name('build.json').read_text())
        assert receipt['module_sha256'][ovp_fixture.name] == sha(ovp_fixture)
        assert receipt['provider_sha256'][framework.name] == sha(framework)
        for name, digest in receipt['source_sha256'].items():
            source = Path(__file__).with_name(name) if name == 'remaining17-ovp-test.c' else power / name
            assert sha(source) == digest, name
        fixtures.append(ovp_fixture)
    count, errors = check_versions([*selected, *(report['read_module'](p) for p in fixtures)], read_symvers(bsp / 'vmlinux.symvers'))
    assert not errors, errors
    root = lab / 'work' / args.label
    root.mkdir()
    load = root / 'remaining17.load'
    load.write_text(''.join(m.path.name + '\n' for m in selected))
    names = root / 'remaining17.names'
    names.write_text(''.join(n + '\n' for n in candidates))
    kernel = lab / 'work/x6833b-v3b/Image'
    qemu = shutil.which('qemu-system-aarch64')
    dtb = root / 'virt8.dtb'
    subprocess.run([qemu, '-machine', f'virt,gic-version=3,dumpdtb={dtb}', '-cpu', 'max',
                    '-smp', '8', '-m', '1024', '-display', 'none', '-nodefaults'], check=True,
                   stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    compat = subprocess.check_output(['fdtget', '-t', 's', lab / 'work/vm/virt-compat.dtb', '/', 'compatible'], text=True).split()
    subprocess.run(['fdtput', '-t', 's', dtb, '/', 'compatible', *compat], check=True)
    subprocess.run(['fdtput', '-t', 's', dtb, '/', 'model', 'linux,dummy-virt'], check=True)
    guard = root / 'guard.dtb'
    shutil.copyfile(dtb, guard)
    subprocess.run(['fdtput', '-p', '-c', dtb, '/remaining17-fixture'], check=True)
    if args.ovp_fixture:
        base = '/remaining17-fixture/'
        for node, compatible, phandle in (
                ('ovp-pmic', ['x6833b,ovp-ram-pmic', 'mediatek,mt6357'], '7fff0001'),
                ('ovp-unsupported-pmic', ['mediatek,mt6366'], '7fff0002')):
            subprocess.run(['fdtput', '-p', '-c', dtb, base + node], check=True)
            subprocess.run(['fdtput', '-t', 's', dtb, base + node, 'compatible', *compatible], check=True)
            subprocess.run(['fdtput', '-t', 'x', dtb, base + node, 'phandle', phandle], check=True)
        for node, phandle in (('ovp-owner', '7fff0001'), ('ovp-unsupported-owner', '7fff0002')):
            subprocess.run(['fdtput', '-p', '-c', dtb, base + node], check=True)
            subprocess.run(['fdtput', '-t', 'x', dtb, base + node, 'pmic', phandle], check=True)
    bindir = root / 'bin'
    bindir.mkdir()
    wrapper = bindir / 'qemu-system-aarch64'
    wrapper.write_text('#!/bin/bash\nset -eu\nargs=()\nwhile (( $# )); do\n'
                       'case "$1" in -smp) shift; args+=(-smp 8);; *) args+=("$1");; esac\n'
                       'shift\ndone\nexec ' + qemu + ' "${args[@]}"\n')
    wrapper.chmod(0o700)
    env = dict(os.environ, SRC=str(src), LAB=str(lab), PATH=str(bindir) + os.pathsep + os.environ['PATH'])
    results = {}
    for phase in ('combined', 'guard'):
        script = Path(__file__).with_name('remaining17-' + ('combined-test.sh' if phase == 'combined' else 'autok-guard-test.sh'))
        inputs = {'remaining17-autok-test.ko': fixture}
        if args.fingerprint_fixture:
            inputs['stock-fingerprint-fixture.ko'] = fp_fixture
            inputs['stock-fingerprint-io'] = args.fingerprint_client.resolve(strict=True)
        if args.ovp_fixture:
            inputs['remaining17-ovp-fixture.ko'] = ovp_fixture
        if phase == 'combined':
            inputs.update({'remaining17.load': load, 'remaining17.names': names})
            inputs.update({'modules/' + m.path.name: m.path for m in selected})
            if args.focus_fingerprint:
                inputs['remaining17-skip-core-tests'] = load
            if args.class_fixture:
                inputs['remaining17-class-test.ko'] = fixtures[1]
        else:
            # Exercise refusal of BOTH fixtures without ever exposing devices.
            inputs['mtk-mmc-autok.ko'] = batch / 'mtk-mmc-autok/mtk-mmc-autok.ko'
            if args.class_fixture or args.ovp_fixture:
                inputs.update({'remaining17.load': load})
                inputs.update({'modules/' + m.path.name: m.path for m in selected})
            if args.class_fixture:
                inputs['remaining17-class-test.ko'] = fixtures[1]
        command = [sys.executable, str(lab / 'work/vm/run.py'), str(script), args.label + '-' + phase,
                   '--kernel', str(kernel), '--board-loop', '--timeout', '240']
        for name, path in inputs.items():
            command.extend(['--input', name, str(path)])
        proc = subprocess.run(command, env=dict(env, VM_DTB=str(dtb if phase == 'combined' else guard)), capture_output=True, text=True)
        (root / (phase + '-host.txt')).write_text(proc.stdout + proc.stderr)
        log = lab / 'logs' / (args.label + '-' + phase + '.log')
        text = clean_log(log.read_text()) if log.exists() else ''
        valid = proc.returncode == 0 and all(text.splitlines().count(marker) == 1 for marker in
            ('DRIVERS result=0', 'TEST-END', 'X6833B-QEMU done')) and not re.search(
            r'Kernel panic|\bBUG:|Oops:|WARNING: CPU|Unknown symbol|disagrees about version|Protected symbol| FAIL ', text)
        if phase == 'combined':
            counts = re.findall(r'^REMAINING17 autok-pass=([123]) cases=(\d+)\s*$', text, re.M)
            valid = valid and (not counts if args.focus_fingerprint else
                len(counts) == 3 and all(int(c) >= 300 for _, c in counts))
            if args.class_fixture:
                class_counts = re.findall(r'^REMAINING17 class-pass=([123]) cases=(\d+)\s*$', text, re.M)
                valid = valid and (not class_counts if args.focus_fingerprint else
                    len(class_counts) == 3 and all(int(c) >= 100 for _, c in class_counts))
            else:
                class_counts = []
            if args.fingerprint_fixture:
                fingerprint_counts = re.findall(r'^STOCK-FINGERPRINT cases=(\d+) result=0\s*$', text, re.M)
                valid = valid and len(fingerprint_counts) == 1 and int(fingerprint_counts[0]) >= 500
            else:
                fingerprint_counts = []
            ovp_counts = re.findall(r'^REMAINING17 ovp cases=(\d+) result=0\s*$', text, re.M)
            if args.ovp_fixture:
                valid = valid and len(ovp_counts) == 1 and int(ovp_counts[0]) >= 30
        else:
            counts = []
            class_counts = []
            fingerprint_counts = []
            ovp_counts = []
            valid = valid and text.splitlines().count('REMAINING17 guard-refused=1') == 1
            if args.class_fixture:
                valid = valid and text.splitlines().count('REMAINING17 class-guard-refused=1') == 1
            if args.fingerprint_fixture:
                valid = valid and text.splitlines().count('REMAINING17 fingerprint-guard-refused=1') == 1
            if args.ovp_fixture:
                valid = valid and text.splitlines().count('REMAINING17 ovp-guard-refused=1') == 1
        results[phase] = {'result': 0 if valid else 1, 'process_returncode': proc.returncode,
                          'log': str(log.relative_to(lab)), 'log_sha256': sha(log) if log.exists() else None,
                          'autok_checks_per_reload': [int(c) for _, c in counts],
                          'class_checks_per_reload': [int(c) for _, c in class_counts],
                          'fingerprint_user_checks': [int(c) for c in fingerprint_counts],
                          'ovp_checks': [int(c) for c in ovp_counts]}
        print(proc.stdout[-2500:] + proc.stderr[-1500:], flush=True)
        if not valid:
            break
    passed = len(results) == 2 and not any(r['result'] for r in results.values())
    (root / 'result.json').write_text(json.dumps({
        'purpose': __doc__, 'result': 0 if passed else 1,
        'candidate_count': 17, 'reference_only_stock_rows': [n for n, r in result['modules'].items() if r.get('reference_only')],
        'closure_imports': count, 'loaded_closure_modules': len(selected),
        'batch_result_sha256': sha(batch / 'result.json'), 'kernel_sha256': sha(kernel),
        'module_sha256': {m.path.name: sha(m.path) for m in selected}, 'fixture_sha256': sha(fixture),
        'fixture_sha256_all': {p.name: sha(p) for p in fixtures},
        'fingerprint_override': fingerprint_override,
        'charger_framework_override_sha256': sha(framework) if args.ovp_fixture else None,
        'core_api_tests_repeated': not args.focus_fingerprint,
        'fingerprint_client_sha256': sha(args.fingerprint_client.resolve()) if args.fingerprint_client else None,
        'fingerprint_test_source_sha256': {p.name: sha(p) for p in Path(__file__).parent.glob('stock-fingerprint-*') if p.is_file()},
        'test_source_sha256': {p.name: sha(p) for p in Path(__file__).parent.glob('remaining17-*') if p.is_file()},
        'results': results, 'physical_validation': False, 'stock_ports_completed': False,
        'phone_stage_changed': False, 'flash_package_created': False,
    }, indent=2) + '\n')
    return 0 if passed else 1


if __name__ == '__main__':
    raise SystemExit(main())
