#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Resolve and load the production EROFS with Android's two real modprobe binaries."""
import argparse
import json
from pathlib import Path
import re
import tempfile

import backlight_guest as pwm
from build import digest
from display_image import TARGETS, TEST12, identity
import guest
from package import expected_dependencies
from pair import IMAGE_SHA, REPACK, require, sha
import phone_guest
from ports_guest import FPS_SYSFS
from remote import Remote
from scp_guest import PEER_BOOT, peer_files, tree_file, validate
from stock_stage import DLKM, GROUPS, norm
from wrap import CAPACITY

SETUP = '''
exec 3>&1
exec >/tmp/stock-checks
trap 'cat /tmp/stock-checks >&3' EXIT
cp /system/etc/ld.config.txt /linkerconfig/ld.config.txt
export LD_LIBRARY_PATH=/system/lib64 LC_ALL=C
snapshot() {
    awk -v phase="$1" '$5 != "Live" {exit 1} {print "LIVE:" phase ":" $1}' /proc/modules
}
cd /lib/modules
cmp modules.load modules.load.recovery
sha256sum -c /e3-stage.sha256 >/dev/null
/system/bin/modprobe -d . --all="$early_list"
snapshot vendor_boot
echo EARLY-OK
losetup -r /dev/block/loop2 /test.img
mount -t erofs -o ro /dev/block/loop2 /vendor_dlkm
mkdir -p /vendor/lib
ln -s /vendor_dlkm/lib/modules /vendor/lib/modules
cd /vendor/lib/modules
sha256sum -c /sums >/dev/null
set -- *.ko
test $# = 170
for resolver in toolbox toolbox_ramdisk; do
    ln -sf "$resolver" /system/bin/modprobe
    /system/bin/modprobe -D -d . "$@" >/tmp/deps
    sha256sum /tmp/deps
    echo INDEX:$resolver
done
'''

CHECK = '''
test -e /sys/class/pnpmgr/pnpmgr/dev
test "$(find /sys/pnpmgr -type f | wc -l)" -eq 53
test -f /proc/defrag_gc_status
test -d /sys/bus/platform/drivers/snd_scp_audio
test ! -e /sys/bus/platform/devices/snd_scp_audio
test -d /sys/bus/i2c/drivers/haptic_nv
test -d /sys/bus/i2c/drivers/fshaptic
test ! -e /sys/class/leds/foursemi_vibrator
test ! -e /sys/class/misc/vcp
grep spm-irq /proc/interrupts
grep -E '^name[[:space:]]+: lzo(-rle)?$' /proc/crypto
echo MODULES-BEGIN
cat /proc/modules
echo MODULES-END
'''


def actions(manifest, resolver):
    early = 'modules.load.recovery' if resolver == 'toolbox' else 'modules.load'
    script = f'ln -sf {resolver} /system/bin/modprobe\nearly_list={early}\n' + SETUP
    script += f'ln -sf {resolver} /system/bin/modprobe\n'
    # Let the Android loader insert SCP in modules.load order. Only the QEMU
    # peripheral runs concurrently, once the real driver can take interrupts.
    script += '''insmod /virt-fmeter.ko
(
    trap - EXIT
    for i in $(seq 1 500); do
        grep -q '^scp .* Live ' /proc/modules && break
        sleep 0.05
    done
    grep -q '^scp .* Live ' /proc/modules
''' + PEER_BOOT + ''') >/tmp/peer-checks &
peer=$!
/system/bin/modprobe -d . --all=modules.load
wait "$peer"
cat /tmp/peer-checks
snapshot vendor_dlkm
echo AUTO-OK
'''
    for name in manifest['insmod']:
        script += 'insmod /vendor/lib/modules/' + name + '\n'
    script += '''for m in fpsgo tran_fre; do
    if insmod /vendor/lib/modules/$m.ko 2>/tmp/repeat; then exit 7; fi
    grep -q 'File exists$' /tmp/repeat
    test -d /sys/module/$m
done
snapshot insmod
echo RC-OK
'''
    script += '/system/bin/modprobe -d . ' + ' '.join(manifest['optional']) + '\n'
    script += 'echo OPTIONAL-OK\n'
    # Use fresh resolver state for each spelling. A single libmodprobe instance
    # skips alias targets already seen by the same process.
    script += 'for name in ' + ' '.join(manifest['stock_aliases']) + '''; do
    /system/bin/modprobe -q -d . "$name"
    echo ALIAS:$name
done
if /system/bin/modprobe -q -d . x6833b_no_such_driver; then exit 8; fi
'''
    for name in manifest['split_btf']:
        script += 'sha256sum /sys/kernel/btf/' + norm(name) + '\n'
    for name in TARGETS:
        key = norm(name)
        script += f'sha256sum /sys/kernel/btf/{key} /sys/module/{key}/notes/.note.gnu.build-id\n'
    return script + FPS_SYSFS + CHECK + pwm.PWM


def check_stages(text, manifest):
    expected = set()
    for phase in GROUPS[:-1]:
        if phase == 'vendor_dlkm':
            expected.add('virt_fmeter')
        expected.update(norm(n) for n in manifest[phase])
        seen = re.findall(r'^LIVE:' + phase + r':([\w.-]+)$', text, re.M)
        require(len(seen) == len(expected) and set(seen) == expected,
                'wrong live modules after ' + phase + ': ' + str(set(seen) ^ expected))


def execute(boot, test9, vendor_boot, pair, stage, wrapped, bundle, fixture, busybox, firmware,
            probes, merged, log, resolver):
    manifest = json.loads((stage / 'stages.json').read_text())
    source = DLKM['validate_source'](stage)
    image = wrapped / 'vendor_dlkm.img'
    report = json.loads((wrapped / 'verified.json').read_text())
    require(len(source) == 174 and image.stat().st_size == CAPACITY and report['sha256'] == digest(image)
            and digest(pair / 'Image') == IMAGE_SHA and digest(vendor_boot) == manifest['vendor_boot_sha256']
            == TEST12, 'wrong guest inputs')
    records = REPACK['unpack'](vendor_boot.read_bytes())[0]
    display = {n: identity(records['lib/modules/' + n][1]) for n in TARGETS}
    require({n: v['sha256'] for n, v in display.items()} == TARGETS and display == manifest['display'] and
            records['lib/modules/modules.load'][1].decode().splitlines() == manifest['vendor_boot'],
            'first stage mismatch')
    indexes = sha(expected_dependencies(stage / DLKM['PREFIX']))
    with tempfile.TemporaryDirectory(dir=log.parent) as tmp:
        work = Path(tmp).resolve()
        files, script = phone_guest.recovery_files(boot, test9, stage, work, early=False)
        files['vendor_boot_a.img'] = vendor_boot
        for name, (_, data) in records.items():
            if name == 'e3-stage.sha256' or name.startswith('lib/modules/'):
                path = work / Path(name).name
                path.write_bytes(data)
                files[name] = path
                if Path(name).name in manifest['vendor_boot']:
                    require(sha(data) == manifest['sha256']['vendor_boot/' + name], 'wrong ' + name)
        files['test.img'] = image
        files['sums'] = work / 'sums'
        files['sums'].write_text(''.join(f'{h}  {n}\n' for n, h in sorted(source.items())))
        files.update(peer_files(probes, bundle, stage))
        scp_tree, registers = tree_file(fixture, merged, work)
        tree = work / 'combined.dtb'
        pwm.pwm_tree(scp_tree, merged, tree, 'mtk_leds')
        remote = Remote()
        text = guest.run(pair / 'Image', tree, busybox, script + actions(manifest, resolver),
                         files, log, timeout=720, firmware=firmware, registers=registers, ram_peer=remote)
    validate(text, 'board')
    activity = remote.verify(True)
    check_stages(text, manifest)
    require(text.count(indexes + '  /tmp/deps\n') == 2 and
            re.findall(r'^ALIAS:(\S+)$', text, re.M) == list(manifest['stock_aliases']) and
            set(re.findall(r'^name\s+: (lzo(?:-rle)?)$', text, re.M)) == {'lzo', 'lzo-rle'} and
            all(text.count(n + '\n') == 1 for n in ('EARLY-OK', 'AUTO-OK', 'RC-OK', 'OPTIONAL-OK',
                                                   'INDEX:toolbox', 'INDEX:toolbox_ramdisk', 'FPS-SYSFS:OK')),
            'incomplete Android checks')
    block = text.split('MODULES-BEGIN\n')[1].split('MODULES-END')[0]
    live = set(re.findall(r'^([\w.-]+) \d+ \d+ .* Live ', block, re.M))
    expected = {norm(n) for g in GROUPS for n in manifest[g]} | {'virt_fmeter'}
    require(len(live) == 357 and live == expected, 'unexpected modules: ' + str(live ^ expected))
    for name, h in manifest['split_btf'].items():
        require(h + '  /sys/kernel/btf/' + norm(name) + '\n' in text, 'wrong BTF: ' + name)
    for name, info in display.items():
        key = norm(name)
        require(info['btf'] + f'  /sys/kernel/btf/{key}\n' in text and
                info['note_sha256'] + f'  /sys/module/{key}/notes/.note.gnu.build-id\n' in text,
                'wrong live display driver: ' + name)
    pwm.check_pwm(text, 'mtk_leds', True)
    print(resolver, '186 early, 146 automatic, 10 explicit, two repeats, 14 optional, two built-in;',
          len(manifest['stock_aliases']), 'aliases;', len(manifest['split_btf']) + len(display),
          'live BTF; both display IDs and eight PWM states;', activity)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ('boot test9 vendor_boot pair stage wrapped bundle fixture busybox firmware '
                'probes merged log').split():
        parser.add_argument(arg, type=Path)
    parser.add_argument('--resolver', choices=('toolbox', 'toolbox_ramdisk'), default='toolbox')
    execute(**vars(parser.parse_args()))
