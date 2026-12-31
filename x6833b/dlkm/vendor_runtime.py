#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Assemble the V753 userspace dependencies for a diskless QEMU guest."""
from pathlib import Path
import re
import shutil

from elftools.elf.elffile import ELFFile
from build import digest
from pair import require, sha

DAEMON = 'vendor/bin/mt6789/v3avpud.mt6789'
PROFILES = {DAEMON: (32, 37, 'a630924f65af1d0819117137af086592226d6ef5e1e0a8bb852a72facbbfb6aa')}


def closure(entry, rom, runtime, vndk):
    bits, count, expected = PROFILES[entry]
    lib = 'lib64' if bits == 64 else 'lib'
    linker = 'linker64' if bits == 64 else 'linker'
    search = [runtime / lib / 'bionic', runtime / lib, rom / 'vendor' / lib / 'mt6789',
              rom / 'vendor' / lib, vndk / lib, rom / 'system/system' / lib, rom / 'system_ext' / lib]
    paths = {Path(entry).name: rom / entry}
    queue = list(paths.values())
    for path in queue:
        require(path.is_file() and not path.is_symlink(), 'missing V753 input: ' + str(path))
        with path.open('rb') as stream:
            elf = ELFFile(stream)
            require(elf.elfclass == bits, 'wrong ELF class: ' + str(path))
            for tag in elf.get_section_by_name('.dynamic').iter_tags('DT_NEEDED'):
                name = tag.needed
                require(re.fullmatch(r'[A-Za-z0-9_+@.-]+\.so', name), 'unexpected SONAME')
                if name not in paths:
                    found = next((folder / name for folder in search if (folder / name).is_file()), None)
                    require(found, 'missing V753 library: ' + name)
                    paths[name] = found
                    queue.append(found)
    paths[linker] = runtime / 'bin' / linker
    inventory = ''.join(f'{digest(p)}  {name}\n' for name, p in sorted(paths.items()))
    require(len(paths) == count and sha(inventory.encode()) == expected, 'unexpected V753 dependency set')
    return paths


def install(work, files, entry, rom, runtime, vndk):
    lib = 'lib64' if PROFILES[entry][0] == 64 else 'lib'
    script = '''
mkdir -p /system/bin /vendor/bin /vendor/@LIB@ /linkerconfig /dev/socket /dev/__properties__
cat >/linkerconfig/ld.config.txt <<'END'
dir.lab = /vendor/bin
[lab]
namespace.default.isolated = false
namespace.default.search.paths = /vendor/${LIB}
namespace.default.asan.search.paths = /vendor/${LIB}
END
export LD_LIBRARY_PATH=/vendor/@LIB@
mknod -m 666 /dev/urandom c 1 9
mknod -m 666 /dev/random c 1 8
mknod -m 666 /dev/zero c 1 5
chmod 666 /dev/null
'''.replace('@LIB@', lib)
    # guest.run accepts only simple names; restore SONAMEs containing '@' inside the guest.
    for i, (name, src) in enumerate(closure(entry, rom, runtime, vndk).items()):
        tmp = work / f'elf{i}'
        require(tmp.name not in files, 'duplicate ramdisk entry')
        shutil.copyfile(src, tmp)
        if name in ('linker', 'linker64'):
            dest = '/system/bin/' + name
        elif name == Path(DAEMON).name:
            dest = '/vendor/bin/v3avpud'
        else:
            dest = '/vendor/' + lib + '/' + name
        tmp.chmod(0o755 if '/bin/' in dest else 0o644)
        files[tmp.name] = tmp
        script += f'mv /{tmp.name} {dest}\n'
    return script
