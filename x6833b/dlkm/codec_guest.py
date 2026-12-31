#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the V4L2 device contexts against an independent HiOS VCU peer."""
import argparse
import json
from pathlib import Path
import re
import tempfile

from build import HERE, digest
import codec_lab
import guest
from pair import IMAGE_SHA, require
from ports import functions
from test9_stage import norm
from vcu_guest import clients, dependencies, device_tree


def validate(text, split, baseline, stale_control=False):
    require(not (stale_control and baseline), 'choose one control')
    expected = []
    for bits in (32, 64):
        if baseline:
            expected.append(f'CODEC_CONTROL:bits={bits} msg=A100 timeout=1 signal=9')
        if stale_control:
            expected.append(f'CODEC_STALE:bits={bits} msg=A100 timeout=1 signal=9')
        for legacy in ((0,) if baseline or stale_control else (1, 0)):
            for enc, n in enumerate((128, 64)):
                if legacy:
                    expected.append(f'CODEC_RECOVERY:bits={bits} enc={enc} malformed=9 contexts={4-2*enc} extra=1')
                expected.append(f'CODEC_PASS:bits={bits} legacy={legacy} enc={enc} formats={n} sizes={n}')
    require([row for row in text.splitlines() if row.startswith('CODEC_')] == expected,
            'missing, reordered or unexpected codec results')
    count = 2 if baseline or stale_control else 0
    require(text.count('ack time out') == text.count('vcu ipi 1 ack time out !0') == count and
            text.count('vpud killed IPI fail') == count and text.count('msg_id=A100 status=-5') == 2 * baseline and
            not re.search(r'Invalid cmd_number|Unknown cmd|Unknown symbol|disagrees about version|'
                          'invalid module format|Call trace:|module verification failed|X6833B-LAB-FAIL', text),
            'unexpected IPI or module failure')
    for name, btf in split.items():
        require(text.count(btf + '  /sys/kernel/btf/' + norm(name) + '\n') == 1, 'wrong live BTF: ' + name)


def validate_queries(text, service=False):
    events = re.findall(r'X6833B VCU: ([^\n]+)', text)
    init = 'INIT bytes=28 legacy='
    expected = [init + '1'] * 2 if service else [
        init + '1', 'stale query channel=1 bytes=40',
        init + '1', 'stale query channel=3 bytes=40',
        init + '0', 'stale query channel=1 bytes=32',
        init + '0', 'stale query channel=3 bytes=24',
    ] * 2
    require(events == expected, 'unexpected VCU INIT or stale capability dispatch')


SERVICE = r'''
# The kernel must retain its virt model. Present the board's model string
# to the V753 chip-name reader in this disposable guest only.
printf 'MT6789\000' >/tmp/chip
mount -o bind /tmp/chip /proc/device-tree/model
cmp /tmp/chip /proc/device-tree/model
key=$(cat /sys/class/vcu-test/vcu-test/dev)
@LIFE_DEVICE@
mknod -m 660 /dev/vcu c ${key%:*} ${key#*:}
chown 1013:1000 /dev/vcu
sha256sum /sys/kernel/btf/mtk_vcu /sys/kernel/btf/mtk_vcodec_dec /sys/kernel/btf/mtk_vcodec_enc
echo 7 >/proc/sys/kernel/printk
for cycle in 1 2; do
    /vendor/bin/v3avpud -f >/tmp/vpud.log 2>&1 &
    pid=$!
    trap 'cat /tmp/vpud.log; kill -KILL $pid 2>/dev/null || :' EXIT
    for i in $(seq 1 150); do
        kill -0 $pid || exit 1
        if grep -q '88000000 .* /dev/vcu' /proc/$pid/maps &&
            (echo 5 >/sys/module/mtk_vcodec_dec/parameters/query) 2>/dev/null; then break; fi
        usleep 30000
    done
    grep -q '88000000 .* /dev/vcu' /proc/$pid/maps
    echo 5 >/sys/module/mtk_vcodec_dec/parameters/query
    echo DAEMON_START:$cycle
    for dir in dec enc; do
        for n in 3 4; do
            echo $n > /sys/module/mtk_vcodec_$dir/parameters/query
        done
    done
    echo 2 >/sys/module/mtk_vcodec_enc/parameters/query
    @LIFE_RUN@
    kill -TERM $pid
    wait $pid || :
    trap - EXIT
    if (echo 5 >/sys/module/mtk_vcodec_dec/parameters/query) 2>/dev/null; then exit 1; fi
    @LIFE_STOP@
    echo DAEMON_STOP:$cycle
done
umount /proc/device-tree/model
test "$(tr -d '\000' </proc/device-tree/model)" = linux,dummy-virt
'''


def service_script(lifecycle):
    device = '''mknod -m 660 /dev/vcu-test c ${key%:*} ${key#*:}
insmod /lib/modules/vcu_life.ko 3<>/dev/vcu-test
key=$(cat /sys/class/misc/vcu-life/dev)
sha256sum /sys/kernel/btf/vcu_life
life=/sys/module/vcu_life/parameters/lifecycle'''
    run = 'echo "$cycle" >"$life" || { cat "$life"; exit 1; }'
    stop = 'echo LIFE_COUNTS:$(cat "$life")'
    script = SERVICE
    for key, expr in [('DEVICE', device), ('RUN', run), ('STOP', stop)]:
        script = script.replace('@LIFE_' + key + '@', expr if lifecycle else '')
    return script


def validate_service(text, split, lifecycle=False):
    expected = ['CODEC_SERVICE:enc=0 sizes=0 rows=28 avc=1 raw=19',
                'CODEC_SERVICE:enc=0 sizes=1 rows=8 avc=1 raw=0',
                'CODEC_SERVICE:enc=1 sizes=0 rows=19 avc=1 raw=14',
                'CODEC_SERVICE:enc=1 sizes=1 rows=2 avc=1 raw=0']
    rows = re.findall(r'(?:DAEMON_|CODEC_|LIFE_).*', text)
    wanted = []
    for n in (1, 2):
        wanted.extend([f'DAEMON_START:{n}', *expected])
        if lifecycle:
            for cmd, size, callbacks in [('a000', 32, 4), ('a005', 32, 4), ('a004', 32, 4),
                                         ('a003', 32, 4), ('1000', 24, 3), ('1003', 16, 3)]:
                wanted.append(f'LIFE_ACK:cmd={cmd} bytes={size} callbacks={callbacks}')
            wanted.append(f'LIFE_COUNTS:0 {5*n} {5*n} {5*n} {4*n} {n} 0')
        wanted.append(f'DAEMON_STOP:{n}')
    require(rows == wanted, 'V753 codec tables, lifecycle or restart mismatch')
    opened = re.findall(r'mtk_vcu_open name: v3avpud pid (\d+) ', text)
    closed = re.findall(r'mtk_vcu_release name: v3avpud pid (\d+) open_cnt 1', text)
    require(opened == closed and len(set(opened)) == len(opened) == 2 and
            not re.search('VCU is not running|Fatal signal|ack time out|vpud killed IPI fail|Call trace:|'
                          'Unknown symbol|X6833B-LAB-FAIL|'
                          'disagrees about version|module verification failed|CANNOT LINK EXECUTABLE', text),
            'unexpected service or transport failure')
    for name, btf in split.items():
        require(text.count(btf + '  /sys/kernel/btf/' + norm(name) + '\n') == 1, 'wrong live BTF: ' + name)


def execute(pair, stage, bundle, target, peer, vcu, fixture, llvm, busybox, log, baseline=False,
            transport_target=None, service=None, lifecycle=False, stale_control=False):
    require(digest(pair / 'Image') == IMAGE_SHA, 'use the verified BSP kernel')
    require(not stale_control or (transport_target and not baseline and not service),
            'use the TEST16 transport with the synthetic peer only')
    require(not lifecycle or (service and transport_target and not baseline), 'lifecycle requires V753 service')
    guest_mode = 'guest-base' if baseline else 'guest'
    files = dependencies(stage, codec=True)
    split = {}
    for folder, mode in [(target, 'base' if baseline else 'target'),
                         (peer, guest_mode), (vcu, 'guest-life' if lifecycle else guest_mode)]:
        meta = json.loads((folder / 'build.json').read_text())
        require(meta['image'] == IMAGE_SHA and all(digest(folder / n) == h for n, h in meta['modules'].items()),
                'changed guest inputs')
        if folder == vcu:
            helper = 'vcu_life.ko' if lifecycle else 'vcu_peer.ko'
            require(meta['vcu'] == mode and set(meta['modules']) == {'mtk-vcu.ko', helper},
                    'expected a VCU guest build')
            codec_lab.verify_transport(bundle, vcu, mode)
            if transport_target:
                codec_lab.verify_transport(bundle, transport_target, 'base' if baseline else 'target')
                before, after = (functions(f / codec_lab.VCU) for f in (transport_target, vcu))
                require({n for n in before.keys() | after.keys() if before.get(n) != after.get(n)} ==
                        codec_lab.IOMMU_FUNCTIONS, 'unexpected transport fixture differences')
            names = ['mtk-vcu.ko', helper] if lifecycle else ['mtk-vcu.ko']
        else:
            require(meta['codec'] == mode and set(meta['modules']) == codec_lab.REFS.keys() and
                    meta['contract'] == codec_lab.verify(bundle, folder, mode), 'wrong codec build')
            names = list(codec_lab.REFS)
        if folder != target:
            for name in names:
                files['lib/modules/' + name] = folder / name
                split[name] = meta['split_btf'][name]
    for name in codec_lab.REFS:
        before, after = functions(target / name), functions(peer / name)
        require(before.items() <= after.items() and 'request' in after.keys() - before.keys(),
                'guest changed production instructions: ' + name)
    script = 'set -eu\n' + ''.join('insmod /' + f + '\n' for f in files if f != 'lib/modules/vcu_life.ko')
    client = '''
key=$(cat /sys/class/vcu-test/vcu-test/dev)
mknod /dev/vcu-test c ${key%:*} ${key#*:}
sha256sum /sys/kernel/btf/mtk_vcu /sys/kernel/btf/mtk_vcodec_dec /sys/kernel/btf/mtk_vcodec_enc
echo 7 >/proc/sys/kernel/printk
for bits in 32 64; do
    timeout 50 /client$bits @MODE@ >>/tmp/results || { cat /tmp/results; exit 1; }
done
echo 5 >/proc/sys/kernel/printk
cat /tmp/results
'''.replace('@MODE@', 'control' if baseline else 'stale' if stale_control else 'legacy')
    with tempfile.TemporaryDirectory(dir=log.parent) as tmp:
        work = Path(tmp).resolve()
        tree = device_tree(fixture, work)
        if service:
            import vendor_runtime
            require(not baseline and transport_target, 'use both production targets with the V753 service')
            script += vendor_runtime.install(work, files, vendor_runtime.DAEMON, *service) + service_script(lifecycle)
        else:
            files.update({p.name: p for p in clients(llvm, work, HERE / 'codec/client.c')})
            script += client
        text = guest.run(pair / 'Image', tree, busybox, script, files, log, registers=fixture / 'sram.bin',
                         firmware=pair / 'tfa.bin')
    if not baseline and not stale_control:
        validate_queries(text, bool(service))
    if service:
        validate_service(text, split, lifecycle)
        print('V753 v3avpud: two starts, 28 decoder and 19 encoder formats; 8/2 frame sizes, AVC and raw')
        if lifecycle:
            print('V753 AVC control: 12 ACKs, 14 callbacks, eight VB2 and ten scratch pages, two clean stops')
        return
    validate(text, split, baseline, stale_control)
    if stale_control:
        print('TEST16: a stale native query after legacy INIT caused two A100 timeouts and daemon restarts')
        return
    print('VCU: AArch32 and AArch64, native tables, ' +
          ('BSP timeout and daemon restart' if baseline else 'HiOS format and frame-size tables'))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for key in 'pair stage bundle target peer vcu fixture llvm busybox log'.split():
        parser.add_argument(key, type=Path)
    parser.add_argument('--baseline', action='store_true', help='reproduce the original 0xa100 timeout')
    parser.add_argument('--stale-control', action='store_true', help='send a native query after 5.10 INIT on TEST16')
    parser.add_argument('--lifecycle', action='store_true', help='test AVC control messages with guest-life')
    parser.add_argument('--transport-target', type=Path, help='compare the matching IOMMU-enabled VCU build')
    parser.add_argument('--service', type=Path, nargs=3, metavar=('ROM', 'RUNTIME', 'VNDK31'),
                        help='run the unmodified V753 daemon with extracted Android APEX roots')
    execute(**vars(parser.parse_args()))
