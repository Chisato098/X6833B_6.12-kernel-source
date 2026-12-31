#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Exercise either an EROFS Android stage or a separate ELF candidate closure on virt."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import tempfile

from guest import run

# Deferred probe messages can split a shell line on the shared PL011 console.
# Buffer the syscall results in the diskless guest, keeping the kernel log and
# the exact START/PASS/FAIL ordering checks intact.
HEADER = '''set -e
: >/tmp/attempts
load_module() {
    echo START:${1##*/} >>/tmp/attempts
    if insmod "$1"; then echo PASS:${1##*/} >>/tmp/attempts; else echo FAIL:${1##*/} >>/tmp/attempts; fi
}
'''

FOOTER = '''
cat /tmp/attempts
for a in /sys/devices/system/cpu/cpu[0-7]/cpu_capacity; do echo "CAP:$a $(cat $a)"; done
echo MODULES-BEGIN
cat /proc/modules
echo MODULES-END
'''


def analyze(text, groups, resident=()):
    events = re.findall(r'^(START|PASS|FAIL):([\w.+-]+\.ko)$', text, re.M)
    expected = [n for names in groups.values() for n in names]
    if (len(events) != 2 * len(expected) or len(expected) != len(set(expected)) or
            any(events[2 * i] != ('START', n) or events[2 * i + 1] not in (('PASS', n), ('FAIL', n))
                for i, n in enumerate(expected))):
        raise ValueError('incomplete or reordered guest attempts')
    passed = [name for state, name in events if state == 'PASS']
    loaded = set(re.findall(r'^([\w.-]+) \d+ \d+ .* Live ',
                            text.split('MODULES-BEGIN\n')[1].split('MODULES-END')[0], re.M))
    keys = {n[:-3].replace('-', '_') for n in passed}
    if keys.intersection(resident) or keys.union(resident) != loaded:
        raise ValueError(f'loaded set and syscall results disagree: {sorted(keys.union(resident) ^ loaded)}')
    if re.search('disagrees about version|module verification failed|Required key not available|'
                 'invalid module format|Unknown symbol .*err -22', text, re.I):
        raise ValueError('module ABI or signature error')
    return {key: {'attempted': len(names), 'loaded': sum(n in passed for n in names),
                  'failures': [n for n in names if n not in passed]} for key, names in groups.items()}


def execute(stage, erofs, bundle, fixture, busybox, log, closure=False, firmware=None, drm_trial=None,
            scp_peer=None):
    manifest = json.loads((stage / 'stages.json').read_text())
    report = json.loads((stage / 'candidates.json').read_text())
    script = HEADER
    if scp_peer and (closure or not firmware):
        raise ValueError('SCP peer requires full two-stage test and a virt SiP firmware')
    if drm_trial and closure:
        raise ValueError('DRM requires a complete two-stage simulation')
    if closure:
        groups = {'board_cpu': ['mediatek-cpufreq-hw.ko'],
                  'vendor_dlkm.all': report['checks']['vendor_dlkm.all']['dependency_order']}
        files = {'lib/modules/' + n: bundle / 'modules' / n for g in groups.values() for n in g}
        script += ''.join('load_module /' + p + '\n' for p in files)
    else:
        groups = {k: manifest[k] for k in ('vendor_boot', 'vendor_dlkm', 'insmod', 'optional')}
        files = {'lib/modules/' + n: stage / 'vendor_boot/lib/modules' / n for n in groups['vendor_boot']}
        for path, source in files.items():
            if hashlib.sha256(source.read_bytes()).hexdigest() != manifest['sha256']['vendor_boot/' + path]:
                raise ValueError('first-stage content changed')
        if drm_trial:
            # QEMU-only substitution, after checking the original TEST9 manifest.
            # No change to the stage, test image or recovery archive on disk.
            from drm_lab import DRM, TEST9, verify_build
            meta = json.loads((drm_trial / 'build.json').read_text())
            path = 'lib/modules/' + DRM
            if (meta.get('drm') != 'target' or meta['contract'] != verify_build(bundle, drm_trial, 'target')
                    or meta['modules'] != {DRM: hashlib.sha256((drm_trial / DRM).read_bytes()).hexdigest()}
                    or manifest['sha256']['vendor_boot/' + path] != TEST9):
                raise ValueError('invalid DRM trial')
            files[path] = drm_trial / DRM
        script += ''.join('load_module /' + p + '\n' for p in files)
        if drm_trial:
            script += 'sha256sum /sys/kernel/btf/mediatek_drm\n'
        files['test.erofs'] = erofs
        script += '''mknod /dev/loop0 b 7 0
losetup -r /dev/loop0 /test.erofs
mount -t erofs -o ro /dev/loop0 /vendor_dlkm
sha256sum -c /sums >/dev/null
cd /vendor_dlkm/lib/modules
'''
        if scp_peer:
            from scp_guest import PEER_BOOT
            if groups['vendor_dlkm'].count('scp.ko') != 1:
                raise ValueError('expected one automatic SCP insertion')
            script += '''for m in $(cat modules.load); do
    if [ "$m" = scp.ko ]; then insmod /virt-fmeter.ko; fi
    load_module /vendor_dlkm/lib/modules/$m
    if [ "$m" = scp.ko ]; then
''' + PEER_BOOT + '''    fi
done
'''
        else:
            script += 'for m in $(cat modules.load); do load_module /vendor_dlkm/lib/modules/$m; done\n'
        script += ''.join('load_module /vendor_dlkm/lib/modules/' + n + '\n'
                          for n in groups['insmod'] + groups['optional'])
    resident = []
    remote = None
    tree, registers = fixture / 'lab.dtb', fixture / 'sram.bin'
    with tempfile.TemporaryDirectory(dir=log.parent) as tmp:
        if scp_peer:
            from scp_guest import tree_file, validate, peer_files
            from remote import Remote
            remote = Remote()
            probes, merged = scp_peer
            tree, registers = tree_file(fixture, merged, Path(tmp).resolve())
            files.update(peer_files(probes, bundle, stage))
            # Only the RAM-backed calibration provider must remain loaded. Neither
            # fixture lives under a module directory, or enters modules.load.
            resident.append('virt_fmeter')
            script += 'grep spm-irq /proc/interrupts\n'
        if not closure:
            files['sums'] = Path(tmp) / 'sha256sums'
            files['sums'].write_text(''.join(f'{h}  /{p}\n' for p, h in manifest['sha256'].items()
                                             if p.startswith('vendor_dlkm/')))
        text = run(bundle / 'Image.gz', tree, busybox, script + FOOTER, files, log,
                   timeout=480, registers=registers, firmware=firmware, ram_peer=remote)
    result = analyze(text, groups, resident)
    if scp_peer:
        activity = remote.verify(True)
        validate(text, 'board')
        if 'stock' in manifest and any(group['failures'] for group in result.values()):
            raise ValueError('incomplete two-stage load: ' + str(result))
        result['virt_scp'] = {'resident': resident, 'calibration_replies': 3, 'spm_irq': 169, **activity}
    if drm_trial and meta['split_btf'][DRM] + '  /sys/kernel/btf/mediatek_drm' not in text:
        raise ValueError('DRM runtime BTF mismatch')
    result['capacities'] = [int(n) for n in re.findall(r'^CAP:.*/cpu_capacity (\d+)$', text, re.M)]
    print(json.dumps(result, indent=2))
    with log.with_suffix('.results.json').open('x') as output:
        json.dump(result, output, indent=2)
        output.write('\n')
    return result


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ('stage', 'erofs', 'bundle', 'fixture', 'busybox', 'log'):
        parser.add_argument(arg, type=Path)
    parser.add_argument('--closure', action='store_true')
    parser.add_argument('--firmware', type=Path)
    parser.add_argument('--drm-trial', type=Path, help='isolated QEMU target build; never changes the stage')
    parser.add_argument('--scp-peer', nargs=2, type=Path, metavar=('PROBES', 'MERGED_DTB'),
                        help='add QEMU-only SCP and SPM peripherals with separate SiP firmware')
    execute(**vars(parser.parse_args()))
