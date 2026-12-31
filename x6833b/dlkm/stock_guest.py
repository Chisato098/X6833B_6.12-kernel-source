#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Resolve and load the production EROFS with Android's two real modprobe binaries."""
import argparse
from io import BytesIO
import json
from pathlib import Path
import re
import tempfile

from elftools.elf.elffile import ELFFile

import backlight_guest as pwm
from build import digest, module_versions
from display_image import (AFBC_RELEASES, RELEASES, TARGETS, TEST13, TEST15, TEST17, TEST19, TEST21,
                           TEST22, TEST23, TEST24, TEST25, identity, merged_hash)
import fox_report
import guest
from package import expected_dependencies
from pair import IMAGE_SHA, NOTE, REPACK, require, sha
import phone_guest
from ports_guest import FPS_SYSFS
from remote import Remote
from scp_guest import PEER_BOOT, peer_files, tree_file, validate
from stock_stage import DLKM, GPU, GROUPS, VIDEO, norm
from wrap import CAPACITY

FULL = '2018fc760d11e295962e6edb3931c223ff08cda9af796ed71f0cad9ba4cd7785'
PERIPHERALS = '83442c5dbcd092ddd5716d3a2fcd7d3284980379becee90de40558954c8751e4'
VIDEO_STAGES = {
    (TEST25, PERIPHERALS): '4c9839e0f6024a70a8555eb2cfa3a26b6a5cc2943b1584357e5378aea6da5c52',
    (TEST24, FULL): '4758543c03efd1846b9924a6b7123909e79249270c219c4fc9c5023166a150cd',
    (TEST23, FULL): '8597027571839d425a2a9c4718de010e0f34ffd99f6db74ff9f966dfe692b181',
    (TEST22, FULL): '708d1a93b65cdeb96af9536867c061cfbcb107d85a592d895ab3689ba280b6cc',
    (TEST15, fox_report.VIDEO_DLKM): '87d5faaf038408a4a43f2ffe083f1e916bb83fde13ef08c261a68f3ce6efccc7',
    (TEST17, fox_report.VIDEO_DLKM): '708929d3961131f8b6083fad88442b0e56f84b0a7d4068efb8ae63023f9b3987',
    (TEST19, fox_report.VIDEO_DLKM): 'f3352d7c617a7113497eae7cb1e1972731639ac2bd1dda26ab3f4a70a3186393',
    (TEST19, fox_report.TEST20): '3f04e23c788710d1f590f7f6c1a9bd6b56e12e2870e535b1a67ff08a2afc8fe0',
    (TEST21, fox_report.TEST20): '4ce709fb0bdab0e2d694c183ca4820aec12d61ea747149e4be027331eae453e1',
    (TEST21, fox_report.VIDEO_DLKM): '2c669c6f0bf8781b0a5ced4a7b297d0bd3fa3658319327b9c935ca5247a38b9c',
}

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
test $# = @COUNT@
for resolver in toolbox toolbox_ramdisk; do
    ln -sf "$resolver" /system/bin/modprobe
    /system/bin/modprobe -D -d . "$@" >/tmp/deps
    sha256sum /tmp/deps
    echo INDEX:$resolver
done
'''

CHECK = '''
sha256sum -c /identities >/tmp/live-ids || { cat /tmp/live-ids; exit 1; }
echo LIVE-IDENTITIES:$(grep -c ': OK$' /tmp/live-ids)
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


RADIO_CONTROL = '''
test ! -e /sys/module/wmt_drv
test ! -e /sys/module/btif_drv
test ! -e /sys/module/connadp
echo 3 >/proc/sys/kernel/printk
# Android's toybox makes a single attempt. This guest's BusyBox retries
# failed finit_module with init_module, producing two sets of errors.
if /system/bin/toybox insmod /vendor/lib/modules/bt_drv_connac1x.ko 2>/tmp/bt-error; then exit 11; fi
test ! -e /sys/module/bt_drv_connac1x
dmesg | grep 'bt_drv_connac1x: Unknown symbol ' | sed 's/^.*bt_drv_connac1x: /EARLY-BT:/'
echo 6 >/proc/sys/kernel/printk
echo READY-NO:deferred
'''


def actions(manifest, resolver, radio=False):
    early = 'modules.load.recovery' if resolver == 'toolbox' else 'modules.load'
    resident = manifest.get('resident', [])
    script = f'ln -sf {resolver} /system/bin/modprobe\nearly_list={early}\n'
    script += SETUP.replace('@COUNT@', str(170 + len(resident)))
    script += f'ln -sf {resolver} /system/bin/modprobe\n'
    if radio:
        script += RADIO_CONTROL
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
# init.insmod.mt6789.cfg: modprobe|* expands to this invocation in init.insmod.sh.
/system/bin/modprobe -a -d /vendor/lib/modules $(cat /vendor/lib/modules/modules.load)
wait "$peer"
cat /tmp/peer-checks
snapshot vendor_dlkm
echo AUTO-OK
'''
    for name in manifest['insmod']:
        script += 'insmod /vendor/lib/modules/' + name + '\n'
        if name == 'wmt_drv.ko':
            script += 'test -s /sys/class/wmtdetect/wmtdetect/dev\n'
        if name == 'bt_drv_connac1x.ko':
            script += '''test -s /sys/class/stpbt/stpbt/dev
test -e /proc/driver/bt_dbg
test -e /sys/module/wmt_drv/holders/bt_drv_connac1x
echo READY-YES:bound
'''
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
    if resident:
        # Resolve stock requests from the new root with no /lib/modules paths.
        # Keep the original insertion order and check resident build IDs below.
        # Use 6.12 dependency order: FPSGO now imports CM. In the old 5.10
        # order a single libmodprobe skips both already-seen CM alias targets
        # and reports EEXIST for the two subsequent noncanonical requests.
        by_provider = {v['provider']: n for n, v in manifest['stock'].items() if v['stage'] != 'built-in'}
        stock = [by_provider[n] for phase in GROUPS for n in manifest[phase] if n in by_provider]
        require(len(stock) == 200 and len(resident) == 38, 'wrong stock or early request count')
        script += 'for name in ' + ' '.join(resident) + '''; do
    cmp "$name" "/lib/modules/$name"
done
'''
        script += '/system/bin/modprobe -a -d . ' + ' '.join(stock) + '\necho STOCK:200\n'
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
    return script + FPS_SYSFS + pwm.PWM + CHECK


def split_count(manifest):
    expected = {name + '.ko' for name in GPU.values()}
    included = expected.intersection(manifest['split_btf'])
    require(not included or included == expected, 'incomplete GPU build pair')
    video = set.union(*VIDEO.values())
    active = video.intersection(manifest['split_btf'])
    require(not active or (active == video and included == expected), 'incomplete VCU and codec set')
    supply = {'mt6358_battery.ko', 'mtk_battery_manager.ko'}
    gauge = supply.intersection(manifest['split_btf'])
    require(not gauge or (gauge == supply and active == video), 'incomplete supply pair')
    peripheral = {'aw862xx_haptic.ko', 'camera_eeprom.ko'}
    devices = peripheral.intersection(manifest['split_btf'])
    require(not devices or (devices == peripheral and gauge == supply), 'incomplete peripheral pair')
    # The prior VCU already carried split BTF. The codecs and gauge pair did not.
    return 37 + len(included) + (2 if active else 0) + len(gauge) + len(devices)


def identities(stage, manifest):
    """Match every resident .ko to the verified bytes of its particular stage."""
    notes, btf = {}, {}
    for phase in GROUPS:
        folder = 'vendor_boot' if phase == 'vendor_boot' else 'vendor_dlkm'
        for name in manifest[phase]:
            key = norm(name)
            path = f'{folder}/lib/modules/{name}'
            raw = (stage / path).read_bytes()
            require(sha(raw) == manifest['sha256'][path], 'stale identity source: ' + name)
            elf = ELFFile(BytesIO(raw))
            note = elf.get_section_by_name('.note.gnu.build-id')
            require(note and note.data().startswith(NOTE) and note.data_size == len(NOTE) + 20 and
                    key not in notes and ('name=' + key).encode() in
                    elf.get_section_by_name('.modinfo').data().split(b'\0'), 'invalid module identity: ' + name)
            notes[key] = sha(note.data())
            # A distilled .BTF.base needs runtime relocation and may differ on
            # this GKI. All ordinary split BTF blobs must match byte for byte.
            section = elf.get_section_by_name('.BTF')
            if section and not elf.get_section_by_name('.BTF.base'):
                btf[key] = sha(section.data())
    require(len(notes) == len(set(notes.values())) == 356 and len(btf) == split_count(manifest),
            'unexpected build ID or BTF inventory')
    return (''.join(f'{h}  /sys/module/{key}/notes/.note.gnu.build-id\n' for key, h in notes.items()) +
            ''.join(f'{h}  /sys/kernel/btf/{key}\n' for key, h in btf.items()))


def check_stages(text, manifest):
    # The PL011 multiplexes kernel and userspace output. A deferred PWM
    # printk can land even between the last character and LF in a snapshot.
    # Keep the raw log and validate all pulse widths before separating it.
    text = re.sub(r'\[ *\d+\.\d+\]\[ *T\d+\] mtk_disp_pwm_apply rate\[3dfd240\] '
                  r'clk_div\[0\] div\[3b9aca00\] high_width\[\d+\] value\[\d+\] period\[2559\]\n', '', text)
    # This kernel prepends new modules to the list backing /proc/modules. The
    # Android loaders run serially; the temporary SCP peer exits before AUTO-OK.
    expected = []
    for phase in GROUPS:
        if phase == 'vendor_dlkm':
            expected.append('virt_fmeter')
        expected.extend(norm(n) for n in manifest[phase])
        if phase == 'optional':
            blocks = re.findall('^MODULES-BEGIN\n(.*?)^MODULES-END$', text, re.M | re.S)
            require(len(blocks) == 1, 'missing or duplicate final /proc/modules')
            seen = re.findall(r'^([\w.-]+) \d+ \d+ .* Live ', blocks[0], re.M)
            require(len(seen) == len(blocks[0].splitlines()), 'non-live module after optional')
        else:
            seen = re.findall(r'^LIVE:' + phase + r':([\w.-]+)$', text, re.M)
        require(len(seen) == len(expected) and set(seen) == set(expected),
                'wrong live modules after ' + phase + ': ' + str(set(seen) ^ set(expected)))
        require(seen[::-1] == expected, 'wrong insertion order after ' + phase)


def radio_check(text, folder, radio):
    before = re.findall(r'^EARLY-BT:Unknown symbol (\w+) \(err -2\)$', text, re.M)
    require(text.count('READY-YES:bound\n') == 1 and text.count('READY-NO:deferred\n') == int(radio)
            and len(before) == text.count('EARLY-BT:') == 18 * int(radio), 'unexpected BT readiness state')
    imports = module_versions(folder / 'bt_drv_connac1x.ko')[0]
    exports = module_versions(folder / 'wmt_drv.ko')[1]
    common = imports.keys() & exports.keys()
    require(len(common) == 18 and all(imports[n] == exports[n] for n in common) and
            (not radio or set(before) == common), 'WMT providers differ from BT requests')


def execute(boot, test9, vendor_boot, pair, stage, wrapped, bundle, fixture, busybox, firmware,
            probes, merged, log, resolver, radio=False, diagnostic=None):
    manifest = json.loads((stage / 'stages.json').read_text())
    source = DLKM['validate_source'](stage)
    image = wrapped / 'vendor_dlkm.img'
    report = json.loads((wrapped / 'verified.json').read_text())
    first = digest(vendor_boot)
    full = report['sha256'] in (FULL, PERIPHERALS)
    require(len(source) == (212 if full else 174) and bool(manifest.get('resident')) == full and
            image.stat().st_size == CAPACITY and report['sha256'] == digest(image)
            and digest(pair / 'Image') == IMAGE_SHA and first == manifest['vendor_boot_sha256']
            and first in RELEASES and digest(merged) == merged_hash(first),
            'wrong guest inputs')
    if first == TEST25:
        require(report['sha256'] == PERIPHERALS and split_count(manifest) == 45 and
                manifest['symbol_versions'] == 20225 and digest(stage / 'stages.json') ==
                VIDEO_STAGES[first, PERIPHERALS], 'wrong AW8622X or EEPROM trial')
    elif first in (TEST23, TEST24):
        require(report['sha256'] == FULL and split_count(manifest) == 43 and manifest['symbol_versions'] == 20220 and
                digest(stage / 'stages.json') == VIDEO_STAGES[first, FULL], 'wrong V753 battery trial')
    elif split_count(manifest) == 41:
        require(digest(stage / 'stages.json') == VIDEO_STAGES.get((first, report['sha256'])) and
                manifest['symbol_versions'] == 20214,
                'wrong V753 video trial')
    elif first != TEST13:
        require(report['sha256'] == fox_report.DLKM and split_count(manifest) == 39 and
                manifest['symbol_versions'] == 20211, 'incomplete GPU pair')
    records = REPACK['unpack'](vendor_boot.read_bytes())[0]
    display = {n: identity(records['lib/modules/' + n][1]) for n in TARGETS}
    require({n: v['sha256'] for n, v in display.items()} == RELEASES[first] and display == manifest['display'] and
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
        files['identities'] = work / 'identities'
        files['identities'].write_text(identities(stage, manifest))
        files.update(peer_files(probes, bundle, stage))
        scp_tree, registers = tree_file(fixture, merged, work)
        tree = work / 'combined.dtb'
        pwm.pwm_tree(scp_tree, merged, tree, 'mtk_leds')
        remote = Remote()
        kernel = pair / 'Image'
        if diagnostic:
            from diagnostic_boot import guest_inputs
            require(first in AFBC_RELEASES, 'diagnostic kernel requires a tested AFBC pair')
            kernel, firmware = guest_inputs(boot, bundle, pair, firmware, files, work, diagnostic)
        text = guest.run(kernel, tree, busybox, script + actions(manifest, resolver, radio),
                         files, log, timeout=720, firmware=firmware, registers=registers, ram_peer=remote,
                         request_enforcing=bool(diagnostic))
    validate(text, 'board')
    activity = remote.verify(True)
    pwm.check_pwm(text, 'mtk_leds', True)
    check_stages(text, manifest)
    radio_check(text, stage / DLKM['PREFIX'], radio)
    btf = split_count(manifest)
    require(text.count(indexes + '  /tmp/deps\n') == 2 and text.count('STOCK:200\n') == int(full) and
            re.findall(r'^ALIAS:(\S+)$', text, re.M) == list(manifest['stock_aliases']) and
            set(re.findall(r'^name\s+: (lzo(?:-rle)?)$', text, re.M)) == {'lzo', 'lzo-rle'} and
            all(text.count(n + '\n') == 1 for n in ('EARLY-OK', 'AUTO-OK', 'RC-OK', 'OPTIONAL-OK',
                                                   'INDEX:toolbox', 'INDEX:toolbox_ramdisk', 'FPS-SYSFS:OK',
                                                   f'LIVE-IDENTITIES:{356 + btf}')),
            'incomplete Android checks')
    for name, h in manifest['split_btf'].items():
        require(h + '  /sys/kernel/btf/' + norm(name) + '\n' in text, 'wrong BTF: ' + name)
    for name, info in display.items():
        key = norm(name)
        require(info['btf'] + f'  /sys/kernel/btf/{key}\n' in text and
                info['note_sha256'] + f'  /sys/module/{key}/notes/.note.gnu.build-id\n' in text,
                'wrong live display driver: ' + name)
    print(resolver, '186 early, 146 automatic, 10 explicit, two repeats, 14 optional, two built-in;',
          len(manifest['stock_aliases']), f'aliases; 356 ordered build IDs, {btf} live BTF and eight PWM states;', activity)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--radio', action='store_true', help='also reproduce the charger-mode BT failure before WMT')
    for arg in ('boot test9 vendor_boot pair stage wrapped bundle fixture busybox firmware '
                'probes merged log').split():
        parser.add_argument(arg, type=Path)
    parser.add_argument('--resolver', choices=('toolbox', 'toolbox_ramdisk'), default='toolbox')
    parser.add_argument('--diagnostic', nargs=2, type=Path, metavar=('BOOT_IMG', 'FIPTOOL'))
    execute(**vars(parser.parse_args()))
