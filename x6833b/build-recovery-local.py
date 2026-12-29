#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Incrementally build standalone recovery candidates against prepared 6.12 outputs.

Does not configure/rebuild a kernel, update dist, sign modules, or change staging.
Intended for kernel-API-only drivers and disposable tests (not every DDK target).
"""

import argparse
import hashlib
import json
import os
from pathlib import Path
import runpy
import shutil
import subprocess

from module_abi import check_versions, read_symvers


REPORT = runpy.run_path(str(Path(__file__).with_name('report-bsp.py')))


def source_names(sources):
    names = [p.stem for p in sources]
    if (not names or len(set(names)) != len(names) or
            any(p.suffix != '.c' or not p.stem or
                not REPORT['MODULE_NAME'].fullmatch(p.stem) for p in sources)):
        raise ValueError('provide standalone .c files with distinct simple module names')
    return names


def build(source, prepared, bundle, output, sources, jobs, llvm_bin=None):
    names = source_names(sources)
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
    output.mkdir(parents=True)
    for path in sources:
        shutil.copyfile(path, output / path.name)
    (output / 'Kbuild').write_text('obj-m := ' + ' '.join(n + '.o' for n in names) + '\n')
    env = dict(os.environ, LC_ALL='C')
    if llvm_bin:
        env['PATH'] = str(llvm_bin) + os.pathsep + env.get('PATH', '')
    subprocess.run(['make', '--no-print-directory', '-s', f'-j{jobs}', '-C', str(source),
                    'ARCH=arm64', 'LLVM=1', f'O={prepared}', f'M={output}', 'modules'],
                   env=env, check=True)
    modules = []
    for name in names:
        mod = REPORT['read_module'](output / (name + '.ko'))
        if mod is None or mod.release != release:
            raise ValueError('module release differs from bundle: ' + name)
        modules.append(mod)
    count, errors = check_versions(modules, versions)
    if errors:
        raise ValueError('\n'.join(errors[:30]))
    result = {'purpose': 'Locally compiled candidate/test only; not automatically staged.',
              'release': release, 'module_files': len(modules), 'symbol_versions': count,
              'source_sha256': {p.name: hashlib.sha256(p.read_bytes()).hexdigest() for p in sources},
              'module_sha256': {m.path.name: hashlib.sha256(m.path.read_bytes()).hexdigest()
                                for m in modules},
              'vmlinux_symvers_sha256': hashlib.sha256((bundle / 'vmlinux.symvers').read_bytes()).hexdigest()}
    (output / 'build.json').write_text(json.dumps(result, indent=2) + '\n')
    print(f'{len(modules)} standalone module(s), {count} matching imported-symbol CRCs; not staged')
    return result


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('prepared', type=Path, help='retained prepared kernel output, never a new directory')
    parser.add_argument('bundle', type=Path, help='verified matching BSP bundle')
    parser.add_argument('output', type=Path)
    parser.add_argument('sources', nargs='+', type=Path)
    parser.add_argument('--source', type=Path, default=Path(__file__).resolve().parents[1])
    parser.add_argument('--llvm-bin', type=Path)
    parser.add_argument('--jobs', type=int, default=2)
    args = parser.parse_args()
    if args.jobs < 1:
        parser.error('--jobs must be positive')
    build(args.source.resolve(strict=True), args.prepared.resolve(strict=True),
          args.bundle.resolve(strict=True), args.output.resolve(),
          [p.resolve(strict=True) for p in args.sources], args.jobs,
          args.llvm_bin.resolve(strict=True) if args.llvm_bin else None)
