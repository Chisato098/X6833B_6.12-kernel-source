#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Incrementally build standalone/composite candidates against prepared 6.12 outputs.

Does not configure/rebuild a kernel, update dist, sign modules, or change staging.
Intended for kernel-API-only drivers and disposable tests (not every DDK target).
Use --module-name with optional --headers for a multi-source composite module.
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

from module_abi import check_versions, module_export_records, read_symvers


REPORT = runpy.run_path(str(Path(__file__).with_name('report-bsp.py')))


def source_names(sources):
    names = [p.stem for p in sources]
    if (not names or len(set(names)) != len(names) or
            any(p.suffix != '.c' or not p.stem or
                not REPORT['MODULE_NAME'].fullmatch(p.stem) for p in sources)):
        raise ValueError('provide standalone .c files with distinct simple module names')
    return names


def build(source, prepared, bundle, output, sources, jobs, llvm_bin=None,
          module_name=None, headers=(), include_dirs=(), build_tools=None, provider_roots=(),
          gendwarfksyms=None, provider_overrides=()):
    names = source_names(sources)
    targets, kbuild = build_layout(names, module_name, headers)
    kbuild = include_flags(include_dirs) + kbuild
    for filename in ('Makefile', 'scripts/Makefile.build'):
        if not (source / filename).is_file():
            raise ValueError('incomplete kernel source: ' + filename)
    for filename in ('Module.symvers', 'include/generated/autoconf.h',
                     'include/generated/utsrelease.h', 'include/config/auto.conf'):
        if not (prepared / filename).is_file():
            raise ValueError('prepared matching kernel artifacts required: ' + filename)
    if output.exists() or output.is_symlink():
        raise ValueError('output must be a new directory')
    release = (bundle / 'kernel.release').read_text().strip()
    uts = (prepared / 'include/generated/utsrelease.h').read_text()
    if f'"{release}"' not in uts or 'x6833b-bsp' not in release:
        raise ValueError('prepared kernel release differs from the verified bundle')
    versions = read_symvers(bundle / 'vmlinux.symvers')
    providers = provider_closure(bundle, provider_roots, release, versions, provider_overrides)
    if set(targets).intersection(m.path.stem for m in providers):
        raise ValueError('candidate must not replace a provider in its own dependency closure')
    output.mkdir(parents=True)
    for path in [*sources, *headers]:
        shutil.copyfile(path, output / path.name)
    (output / 'Kbuild').write_text(kbuild)
    env = dict(os.environ, LC_ALL='C')
    if build_tools:
        for folder in ('bin', 'lib64'):
            if not (build_tools / folder).is_dir():
                raise ValueError('matching build tools require bin and lib64 directories')
        env['PATH'] = str(build_tools / 'bin') + os.pathsep + env.get('PATH', '')
        env['LD_LIBRARY_PATH'] = str(build_tools / 'lib64') + os.pathsep + env.get('LD_LIBRARY_PATH', '')
    if llvm_bin:
        env['PATH'] = str(llvm_bin) + os.pathsep + env.get('PATH', '')
    extra = generator_flags(gendwarfksyms)
    if providers:
        symbols = output / 'providers.symvers'
        symbols.write_text(provider_symvers(providers))
        extra += ['KBUILD_EXTRA_SYMBOLS=' + str(symbols)]
    command = ['make', '--no-print-directory', '-s', f'-j{jobs}', '-C', str(source),
               'ARCH=arm64', 'LLVM=1', f'O={prepared}', f'M={output}', *extra, 'modules']
    subprocess.run(command, env=env, check=True)
    modules = []
    for name in targets:
        mod = REPORT['read_module'](output / (name + '.ko'))
        if mod is None or mod.release != release:
            raise ValueError('module release differs from bundle: ' + name)
        modules.append(mod)
    count, errors = check_versions([*providers, *modules], versions)
    if errors:
        raise ValueError('\n'.join(errors[:30]))
    result = {'purpose': 'Locally compiled candidate/test only; not automatically staged.',
              'release': release, 'module_files': len(modules), 'symbol_versions': count,
              'source_sha256': {p.name: hashlib.sha256(p.read_bytes()).hexdigest()
                                for p in [*sources, *headers]},
               'module_sha256': {m.path.name: hashlib.sha256(m.path.read_bytes()).hexdigest()
                                 for m in modules},
               'include_directories': [str(p) for p in include_dirs],
               'matching_build_tools': str(build_tools) if build_tools else None,
               'make_command': command,
               'gendwarfksyms': str(gendwarfksyms) if gendwarfksyms else None,
               'gendwarfksyms_sha256': hashlib.sha256(gendwarfksyms.read_bytes()).hexdigest() if gendwarfksyms else None,
                'gendwarfksyms_mode': 'stable' if gendwarfksyms else 'kbuild-default',
                'kcflags': env.get('KCFLAGS', ''),
                'explicit_provider_overrides': {p.name: hashlib.sha256(p.read_bytes()).hexdigest()
                                                for p in provider_overrides},
               'provider_sha256': {m.path.name: hashlib.sha256(m.path.read_bytes()).hexdigest()
                                   for m in providers},
              'vmlinux_symvers_sha256': hashlib.sha256((bundle / 'vmlinux.symvers').read_bytes()).hexdigest()}
    (output / 'build.json').write_text(json.dumps(result, indent=2) + '\n')
    print(f'{len(modules)} candidate module(s), {len(providers)} existing providers, '
          f'{count} matching imported-symbol CRCs in closure; not staged')
    return result


def generator_flags(path):
    if path is None:
        return []
    if (not path.is_absolute() or not path.is_file() or not os.access(path, os.X_OK) or
            not re.fullmatch(r'[A-Za-z0-9_./+-]+', str(path))):
        raise ValueError('generator must be an executable absolute Kbuild-safe path')
    # Android's existing kABI rules require the same stable mode as the BSP.
    # A command-line variable replaces the entire default expression, including
    # its optional --stable suffix: explicitly retain it as one make argument.
    return ['gendwarfksyms=' + str(path) + ' --stable']


def apply_provider_overrides(inventory, overrides, release, read_module=REPORT['read_module'],
                             read_exports=module_export_records):
    """Explicit disposable runtime selection; require the entire original export ABI.

    Ordinary --provider retains ambiguity refusal. No files in the BSP are edited.
    """
    seen = set()
    for path in overrides:
        key = REPORT['module_name'](path.name)
        if key in seen:
            raise ValueError('duplicate provider override: ' + key)
        seen.add(key)
        replacement = read_module(path)
        existing = inventory.get(key, [])
        if replacement is None or replacement.release != release or not existing:
            raise ValueError('override must replace an existing matching provider: ' + key)
        exports = read_exports(path)
        if any(m.vermagic != replacement.vermagic or read_exports(m.path) != exports for m in existing):
            raise ValueError('override changes provider export ABI or vermagic: ' + key)
        inventory[key] = [replacement]


def provider_closure(bundle, roots, release, versions, overrides=()):
    roots = [*roots, *overrides]
    if not roots:
        return []
    for path in roots:
        if path.is_symlink() or not path.is_file() or path.suffix != '.ko':
            raise ValueError('provider must be an actual regular .ko file')
    directories = list(dict.fromkeys([bundle / 'modules', *(p.parent for p in roots)]))
    inventory = REPORT['inventory'](directories)
    apply_provider_overrides(inventory, overrides, release)
    initial = [REPORT['read_module'](p) for p in roots]
    if any(m is None or m.release != release for m in initial):
        raise ValueError('provider release differs from matching bundle')
    magics = {m.vermagic for m in initial}
    if len(magics) != 1:
        raise ValueError('providers have inconsistent vermagic')
    magic = magics.pop()
    order, errors = REPORT['dependency_order'](
        [REPORT['module_name'](p.name) for p in roots], inventory, magic, 'local provider closure')
    if errors:
        raise ValueError('\n'.join(errors[:30]))
    selected = [REPORT['choose_module'](key, inventory, magic) for key in order]
    _, errors = check_versions(selected, versions)
    if errors:
        raise ValueError('provider ABI failure: ' + '\n'.join(errors[:30]))
    return selected


def provider_symvers(providers, read_exports=module_export_records):
    rows, seen = [], set()
    for mod in providers:
        name = mod.path.stem
        if not REPORT['MODULE_NAME'].fullmatch(name):
            raise ValueError('invalid provider module name')
        for symbol, (crc, kind, namespace) in sorted(read_exports(mod.path).items()):
            if (not REPORT['MODULE_NAME'].fullmatch(symbol) or symbol in seen or
                    kind not in ('EXPORT_SYMBOL', 'EXPORT_SYMBOL_GPL') or
                    any(not (c.isalnum() or c == '_') for c in namespace) or
                    not isinstance(crc, int) or not 0 <= crc <= 0xffffffff):
                raise ValueError('invalid or duplicate provider export')
            seen.add(symbol)
            rows.append(f'{crc:#010x}\t{symbol}\t{name}\t{kind}\t{namespace}\n')
    return ''.join(rows)


def include_flags(paths):
    for path in paths:
        if (not path.is_absolute() or not path.is_dir() or
                not re.fullmatch(r'[A-Za-z0-9_./+-]+', str(path))):
            raise ValueError('include directory must be an existing absolute Kbuild-safe path')
    return ('ccflags-y += ' + ' '.join('-I' + str(p) for p in paths) + '\n') if paths else ''


def build_layout(names, module_name=None, headers=()):
    if (len({p.name for p in headers}) != len(headers) or
            any(p.suffix != '.h' or not REPORT['MODULE_NAME'].fullmatch(p.stem) for p in headers)):
        raise ValueError('headers must have distinct simple .h filenames')
    if module_name is None:
        return names, 'obj-m := ' + ' '.join(n + '.o' for n in names) + '\n'
    if not REPORT['MODULE_NAME'].fullmatch(module_name) or module_name in names:
        raise ValueError('composite module needs a distinct simple module name')
    return [module_name], ('obj-m := ' + module_name + '.o\n' + module_name + '-y := ' +
                           ' '.join(n + '.o' for n in names) + '\n')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('prepared', type=Path, help='retained prepared kernel output, never a new directory')
    parser.add_argument('bundle', type=Path, help='verified matching BSP bundle')
    parser.add_argument('output', type=Path)
    parser.add_argument('sources', nargs='+', type=Path)
    parser.add_argument('--source', type=Path, default=Path(__file__).resolve().parents[1])
    parser.add_argument('--llvm-bin', type=Path)
    parser.add_argument('--jobs', type=int, default=2)
    parser.add_argument('--module-name', help='optional composite module name, distinct from its .c components')
    parser.add_argument('--headers', nargs='+', type=Path, default=[])
    parser.add_argument('--include-dir', type=Path, action='append', default=[],
                        help='existing BSP header directory; repeat for distinct include roots')
    parser.add_argument('--build-tools', type=Path,
                         help='matching kernel-build-tools root (bin/pahole and lib64 for gendwarfksyms)')
    parser.add_argument('--gendwarfksyms', type=Path,
                        help='matching generator executable, retaining Android BSP --stable mode')
    parser.add_argument('--provider', type=Path, action='append', default=[],
                         help='actual matching provider .ko; dependencies and original CRC/GPL/namespaces are retained')
    parser.add_argument('--provider-override', type=Path, action='append', default=[],
                         help='EXPLICIT disposable-test replacement of an existing provider with identical export ABI')
    args = parser.parse_args()
    if args.jobs < 1:
        parser.error('--jobs must be positive')
    build(args.source.resolve(strict=True), args.prepared.resolve(strict=True),
          args.bundle.resolve(strict=True), args.output.resolve(),
          [p.resolve(strict=True) for p in args.sources], args.jobs,
           args.llvm_bin.resolve(strict=True) if args.llvm_bin else None,
            args.module_name, [p.resolve(strict=True) for p in args.headers],
            [p.resolve(strict=True) for p in args.include_dir],
            args.build_tools.resolve(strict=True) if args.build_tools else None,
             [p.resolve(strict=True) for p in args.provider],
             args.gendwarfksyms.resolve(strict=True) if args.gendwarfksyms else None,
             [p.resolve(strict=True) for p in args.provider_override])
