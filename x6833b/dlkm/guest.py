#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Run a diskless arm64 lab guest. Preserve every input, including signed modules."""
import argparse
import gzip
import hashlib
import json
from contextlib import ExitStack
from pathlib import Path
import re
import shutil
import struct
import subprocess
import tempfile

INIT = r'''#!/bin/sh
export PATH=/bin
/bin/busybox --install -s /bin
mknod /dev/ttyAMA0 c 204 64
mknod /dev/null c 1 3
mknod /dev/console c 5 1
exec </dev/ttyAMA0 >/dev/ttyAMA0 2>&1
mount -t proc proc /proc
mount -t sysfs sysfs /sys
if [ "$(tr -d '\000' </proc/device-tree/model)" = linux,dummy-virt ]; then
    echo 6 >/proc/sys/kernel/printk
    echo X6833B-LAB-START
    if sh /test.sh; then echo X6833B-LAB-OK; else echo X6833B-LAB-FAIL; fi
fi
poweroff -f
'''


def check_tfa(rom, image):
    """Check the unencrypted TF-A virt FIP BL33 payload against the requested Image."""
    data = memoryview(rom.read_bytes())[0x40000:]
    if len(data) < 176 or struct.unpack_from('<I', data)[0] != 0xaa640001:
        raise ValueError('expected virt BL1 followed by a firmware image package')
    entries = list(struct.iter_unpack('<16sQQQ', data[16:176]))
    if any(entry[0].hex() != uuid for entry, uuid in zip(entries, (
            '5ff9ec0b4d223e4da544c39d81c73f0a', '47d4086d4cfe98469b952950cbbd5a00',
            'd6d0eea7fcead54b97829934f234b6e4', '00' * 16))):
        raise ValueError('expected BL2, BL31 and a Linux BL33 only')
    pos = 176
    for _, start, size, flags in entries[:3]:
        if flags or start != pos or size == 0 or start + size > len(data):
            raise ValueError('unexpected or overlapping virt FIP payloads')
        pos = start + size
    if entries[3][1:] != (pos, 0, 0) or pos != len(data):
        raise ValueError('unexpected virt FIP terminator')
    if (size != image.stat().st_size or
            data[start:] != image.read_bytes()):
        raise ValueError('TF-A does not contain the requested BSP Image')


def run(image, dtb, busybox, script, files, log, timeout=180, registers=None, firmware=None,
        ram_peer=None, *, request_enforcing=False):
    if subprocess.check_output(['fdtget', dtb, '/', 'model']).strip() != b'linux,dummy-virt':
        raise ValueError('expected a QEMU virt DTB')
    with tempfile.TemporaryDirectory(dir=log.parent) as tmp:
        work = Path(tmp).resolve()
        fs = work / 'ram'
        fs.mkdir()
        for name in ('dev', 'proc', 'sys', 'bin', 'tmp', 'vendor_dlkm', 'lib/modules'):
            (fs / name).mkdir(parents=True)
        shutil.copyfile(busybox, fs / 'bin/busybox')
        (fs / 'bin/busybox').chmod(0o755)
        (fs / 'bin/sh').symlink_to('busybox')
        (fs / 'init').write_text(INIT)
        (fs / 'init').chmod(0o755)
        (fs / 'test.sh').write_text(script)
        for name, path in files.items():
            if (not re.fullmatch(r'(lib/modules/)?[a-zA-Z0-9_+.\-]+', name) or
                    (fs / name).exists() or (fs / name).is_symlink()):
                raise ValueError(f'invalid or duplicate initramfs input {name}')
            shutil.copy(path, fs / name)
        if image.suffix == '.gz':
            (work / 'Image').write_bytes(gzip.decompress(image.read_bytes()))
            image = work / 'Image'
        with (work / 'ram.cpio').open('wb') as stream:
            paths = ''.join(f'{p.relative_to(fs)}\n' for p in sorted(fs.rglob('*')))
            subprocess.run(['cpio', '-o', '-H', 'newc', '--quiet', '--owner=0:0'],
                           cwd=fs, input=paths.encode(), stdout=stream, check=True)
        metadata = {'kernel': hashlib.sha256(image.read_bytes()).hexdigest(),
                    'script': hashlib.sha256(script.encode()).hexdigest(),
                    'busybox': hashlib.sha256(busybox.read_bytes()).hexdigest(),
                    'dtb': hashlib.sha256(dtb.read_bytes()).hexdigest(),
                    'inputs': {n: hashlib.sha256((fs / n).read_bytes()).hexdigest() for n in files}}
        psci = subprocess.check_output(['fdtget', dtb, '/psci', 'method']).strip()
        if psci not in (b'hvc', b'smc'):
            raise ValueError('unexpected PSCI transport')
        machine = 'virt,gic-version=3' + (',virtualization=on' if psci == b'smc' else '')
        bootargs = 'console=ttyAMA0 earlycon=pl011,mmio32,0x09000000 rdinit=/init panic=1 loglevel=8'
        if request_enforcing:
            bootargs += ' enforcing=1'
        if psci == b'smc':
            bootargs += ' kvm-arm.mode=nvhe'
        memory = subprocess.check_output(['fdtget', '-tx', dtb, '/memory@40000000', 'reg']).split()
        if memory not in ([b'0', b'40000000', b'0', b'40000000'],
                          [b'0', b'40000000', b'0', b'c0000000']):
            raise ValueError('unexpected QEMU memory map')
        ram_mb = int(memory[3], 16) >> 20
        bootargs += ' android_arch_task_struct_size=512'
        if ram_mb == 3072:
            bootargs += ' tkv=4294930432'
        if firmware:
            if psci != b'smc' or ram_mb != 3072:
                raise ValueError('use a generated 3 GiB EL2 fixture with TF-A')
            check_tfa(firmware, image)
            machine += ',secure=on'
            metadata['firmware'] = hashlib.sha256(firmware.read_bytes()).hexdigest()
        metadata['ram_mb'] = ram_mb
        metadata['machine'] = machine
        metadata['bootargs'] = bootargs
        command = ['qemu-system-aarch64', '-machine', machine, '-cpu', 'max',
                   '-smp', '8', '-m', str(ram_mb), '-nodefaults', '-nic', 'none', '-nographic',
                   '-serial', 'stdio', '-monitor', 'none', '-no-reboot']
        if firmware:
            # Ordinary TF-A reports SMC_UNK for vendor calls. scp_guest.py
            # uses a separate virt-only SiP build for the SCP and SPM tests.
            tree = work / 'tfa.dtb'
            shutil.copyfile(dtb, tree)
            start = 0x48000000
            end = start + (work / 'ram.cpio').stat().st_size
            if end > 0x60000000:
                raise ValueError('initramfs overlaps BL33')
            for name, value in [('bootargs', bootargs), ('linux,initrd-start', start),
                                ('linux,initrd-end', end)]:
                args = ['-t', 's', tree, '/chosen', name, value] if isinstance(value, str) else [
                    '-t', 'x', tree, '/chosen', name, '0', f'{value:x}']
                subprocess.run(['fdtput', *args], check=True)
            subprocess.run(['fdtput', '-t', 's', tree, '/spm@70030000', 'status', 'okay'], check=True)
            subprocess.run(['fdtput', '-r', tree, '/psci'], check=True)
            # QEMU 6.2 virt with EL3 reserves the first flash bank and faults
            # on a non-secure PL061 AMBA peripheral-ID read at 0x09030fe0.
            # Poweroff is via PSCI; no guest GPIO keys or flash are needed.
            for node in ('/gpio-keys', '/pl061@9030000', '/flash@0'):
                subprocess.run(['fdtput', '-t', 's', tree, node, 'status', 'disabled'], check=True)
            metadata['tfa_dtb'] = hashlib.sha256(tree.read_bytes()).hexdigest()
            command += ['-bios', firmware, '-dtb', tree, '-device',
                        f'loader,file={work}/ram.cpio,addr={start:#x},force-raw=on']
        else:
            command += ['-kernel', image, '-dtb', dtb, '-initrd', work / 'ram.cpio', '-append', bootargs]
        if ram_mb == 3072:
            tkv = b'lab.x6833b=qemu\0\0'.ljust(32768, b'\0')
            (work / 'tkv.dat').write_bytes(tkv)
            metadata['tkv'] = hashlib.sha256(tkv).hexdigest()
            command += ['-device', f'loader,file={work}/tkv.dat,addr=0xffff7000,force-raw=on']
        if registers is not None:
            if registers.stat().st_size != 0x200000:
                raise ValueError('unexpected size of QEMU SRAM fixture')
            metadata['registers'] = hashlib.sha256(registers.read_bytes()).hexdigest()
            shutil.copyfile(registers, work / 'sram.dat')
            command += ['-device', f'loader,file={work}/sram.dat,addr=0x70000000,force-raw=on']
        with log.open('xb') as stream, ExitStack() as stack:
            fds = ()
            if ram_peer:
                if not firmware or registers is None or ram_mb != 3072:
                    raise ValueError('RAM peer needs a diskless virt SiP guest')
                fd = stack.enter_context(ram_peer)
                fds = (fd,)
                command[2] += ',memory-backend=labram'
                command += ['-object', f'memory-backend-file,id=labram,size=3G,share=on,mem-path=/proc/self/fd/{fd}']
                metadata['ram_peer'] = type(ram_peer).__name__
            with log.with_suffix('.inputs.json').open('x') as manifest:
                json.dump(metadata, manifest, indent=2)
                manifest.write('\n')
            subprocess.run(command, stdout=stream, stderr=subprocess.STDOUT,
                            check=True, stdin=subprocess.DEVNULL, timeout=timeout, pass_fds=fds)
        text = log.read_text(errors='replace')
        if ('X6833B-LAB-OK' not in text or 'X6833B-LAB-FAIL' in text or
                re.search(r'Kernel panic|Oops:|BUG: |WARNING: CPU|Unable to handle kernel|'
                          r'CFI failure|KASAN: [a-z].* in |Internal error:|kernel BUG at|'
                          r'rcu: .*detected stalls|watchdog: BUG:|list_del corruption', text)):
            raise ValueError(f'guest failure, inspect {log}')
        return text


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ('image', 'dtb', 'busybox', 'script', 'log'):
        parser.add_argument(arg, type=Path)
    parser.add_argument('--file', nargs=2, action='append', default=[], metavar=('NAME', 'PATH'))
    args = parser.parse_args()
    run(args.image, args.dtb, args.busybox, args.script.read_text(), dict(args.file), args.log)
