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
HWC = 'vendor/lib64/hw/hwcomposer.mtk_common.so'
EGL32 = 'vendor/lib/egl/mt6789/libGLES_mali.so'
EGL64 = 'vendor/lib64/egl/mt6789/libGLES_mali.so'
GR32 = 'vendor/lib/hw/mt6789/gralloc.common.so'
GR64 = 'vendor/lib64/hw/mt6789/gralloc.common.so'
GL32 = 'system/system/lib/libGLESv1_CM.so'
GL64 = 'system/system/lib64/libGLESv1_CM.so'
PROFILES = {
    DAEMON: (32, 37, 'a630924f65af1d0819117137af086592226d6ef5e1e0a8bb852a72facbbfb6aa'),
    HWC: (64, 80, 'd2f0b329a9d22b20b7de5f079083aa67073969f305d694487707f7700de0cbc7'),
    EGL32: (32, 66, '4aadaa4303cfef9ebfe1a2f48a669346466adaa7b880ac52a11ea76e2022b7b1'),
    EGL64: (64, 66, '7775d34fc0380bf5387a69d2ae23b2f1cc10aaa775fca1e9843c48b22224e7f7'),
    GR32: (32, 60, '8f539e5cda11d797d2316665579a306cb5c889998170104c50eb595f22d0dab8'),
    GR64: (64, 60, '1be187fa5d6b799ba81d197a8188ed9b2b5c3070bdeb3ea8366a0f5e644b4357'),
    GL32: (32, 32, '2fd389904e386586f0b090d662b5ff7095e6e02f07b4cae8f15a453f9b85d98f'),
    GL64: (64, 32, '8e4b78a4e846c15a3dd98f076c88667a6d797bbb21c76188b28068c9b7e6c21f'),
}

# libbinder_ndk belongs to the system image. Its C++ dependencies differ from
# those of the vendor graphics libraries even though their SONAMEs overlap.
SHARED = ('libc.so', 'libm.so', 'libdl.so', 'libc++.so', 'liblog.so', 'libcutils.so',
          'libvndksupport.so', 'libbase.so', 'libdl_android.so', 'ld-android.so')
GRAPHICS = '''additional.namespaces = system
namespace.default.links = system
namespace.default.link.system.shared_libs = libbinder_ndk.so@GL@
namespace.system.isolated = true
namespace.system.search.paths = /system/${LIB}
namespace.system.links = default
namespace.system.link.default.shared_libs = @SHARED@
'''.replace('@SHARED@', ':'.join(SHARED))


def closure(entry, rom, runtime, vndk):
    bits, count, expected = PROFILES[entry]
    lib = 'lib64' if bits == 64 else 'lib'
    linker = 'linker64' if bits == 64 else 'linker'
    search = [runtime / lib / 'bionic', runtime / lib, rom / 'vendor' / lib / 'mt6789',
              rom / 'vendor' / lib, vndk / lib, rom / 'system/system' / lib, rom / 'system_ext' / lib]
    system = entry in (GL32, GL64)
    if system:
        search = [rom / 'system/system' / lib]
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
                if name not in paths and not (system and name in SHARED):
                    found = next((folder / name for folder in search if (folder / name).is_file()), None)
                    require(found, 'missing V753 library: ' + name)
                    paths[name] = found
                    queue.append(found)
    if not system:
        paths[linker] = runtime / 'bin' / linker
    if not system and entry != DAEMON:
        for name in ('libbinder.so', 'libutils.so'):
            paths['system/' + name] = rom / 'system/system' / lib / name
    require(all(p.is_file() and not p.is_symlink() for p in paths.values()), 'missing or linked V753 inputs')
    inventory = ''.join(f'{digest(p)}  {name}\n' for name, p in sorted(paths.items()))
    require(len(paths) == count and sha(inventory.encode()) == expected, 'unexpected V753 dependency set')
    return paths


def graphics_closure(entry, rom, runtime, vndk):
    """V753 gralloc links system GLES, which needs system libEGL and libunwindstack."""
    require(entry in (EGL32, EGL64), 'gralloc requires the paired EGL client')
    roots = rom, runtime, vndk
    paths = closure(entry, *roots)
    system = closure(GL64 if entry == EGL64 else GL32, *roots)
    require(set(SHARED) <= paths.keys(), 'missing shared Android runtime')
    for extra in ((GR64, HWC) if entry == EGL64 else (GR32,)):
        for name, path in closure(extra, *roots).items():
            if name in system and name not in paths:
                continue
            require(paths.setdefault(name, path) == path, 'conflicting V753 dependency: ' + name)
    require(paths.pop('libbinder_ndk.so') == system['libbinder_ndk.so'], 'wrong Binder namespace')
    for name, path in system.items():
        require(paths.setdefault('system/' + name, path) == path, 'conflicting system ELF: ' + name)
    return paths


def install(work, files, entry, rom, runtime, vndk, *, second_abi=False, gralloc=False):
    lib = 'lib64' if PROFILES[entry][0] == 64 else 'lib'
    script = '''
mkdir -p /system/bin /vendor/bin /vendor/@LIB@ /system/@LIB@ /linkerconfig /dev/socket /dev/__properties__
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
    if entry != DAEMON:
        script = script.replace('[lab]\n', '[lab]\n' + GRAPHICS.replace('@GL@', ':libGLESv1_CM.so' if gralloc else ''))
    if second_abi:
        require(entry == EGL32 and 'lib64elf0' in files, 'install EGL64 first')
        script = 'mkdir -p /vendor/lib /system/lib\n'
    # guest.run accepts only simple names; restore SONAMEs containing '@' inside the guest.
    resolve = graphics_closure if gralloc else closure
    for i, (name, src) in enumerate(resolve(entry, rom, runtime, vndk).items()):
        tmp = work / f'{lib}elf{i}'
        require(tmp.name not in files, 'duplicate ramdisk entry')
        shutil.copyfile(src, tmp)
        if name in ('linker', 'linker64'):
            dest = '/system/bin/' + name
        elif name == Path(DAEMON).name:
            dest = '/vendor/bin/v3avpud'
        elif entry != DAEMON and (name.startswith('system/') or name == 'libbinder_ndk.so'):
            dest = '/system/' + lib + '/' + Path(name).name
        else:
            dest = '/vendor/' + lib + '/' + name
        tmp.chmod(0o755 if '/bin/' in dest else 0o644)
        files[tmp.name] = tmp
        script += f'mv /{tmp.name} {dest}\n'
    return script
