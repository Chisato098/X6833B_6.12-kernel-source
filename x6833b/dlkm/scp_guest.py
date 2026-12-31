#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the SCP probe, mailbox and SPM IRQ with a diskless QEMU peer."""
import argparse
import json
from pathlib import Path
import re
import struct
import subprocess
import tempfile

from board_guest import bindings
from build import digest
import guest
from pair import HERE, IMAGE_SHA, SYM_SHA, require
from ports_guest import closure
from remote import AudioRemote, Remote
from test9_stage import REPORT, check_versions, norm, read_symvers
from vcu_guest import clients

SCP = '/soc/scp@10500000'
DVFS = '/soc/scp-dvfs'
AUDIO = '/snd_scp_audio'
MAILBOX = '/scp_audio_mbox@107ff000'
SPM = 'mtk-lpm-plat-v1-legacy.ko'
RESERVED = '''
    peripheral@72000000 { reg = <0 0x72000000 0 0x400000>; no-map; };
    scp@73000000 {
        compatible = "mediatek,reserve-memory-scp_share";
        reg = <0 0x73000000 0 0x1000000>; no-map;
    };
'''
SUPPLIERS = '''
    osc: syscon@700f0000 { compatible = "syscon"; reg = <0 0x700f0000 0 0x1000>; };
    ctrl: syscon@700f1000 { compatible = "syscon"; reg = <0 0x700f1000 0 0x1000>; };
    infra@700e0000 { compatible = "mediatek,infracfg_ao"; reg = <0 0x700e0000 0 0x1000>; };
    mux: scp-mux { compatible = "fixed-factor-clock"; #clock-cells = <0>;
        clocks = <&pll0>; clock-mult = <1>; clock-div = <1>; };
'''


def tree_file(fixture, merged, work, audio=False, spi=137, mailbox=False):
    bindings(merged)

    def get(*args):
        return subprocess.check_output(['fdtget', *args], text=True).strip().split()

    def copy(node, omit):
        result = ''
        for name in get('-p', merged, node):
            if name in omit or name == 'phandle':
                continue
            data = get('-t', 'bx', merged, node, name)
            raw = ' '.join(b.zfill(2) for b in data)
            result += name + (' = [' + raw + ']' if raw else '') + ';\n'
        return result

    dts = subprocess.check_output(['dtc', '-q', '-I', 'dtb', '-O', 'dts', fixture / 'lab.dtb'], text=True)
    require('linux,dummy-virt' in dts and dts.count('reserved-memory {') == 1, 'expected QEMU virt')
    dts = dts.replace('/ {', '/ {\n x6833b,scp-ram;', 1)
    index = dts.index('sram@70000000 {')
    dts = dts[:index] + RESERVED + dts[index:dts.rindex('};')] + SUPPLIERS
    for i, mhz in enumerate((26, 624, 546, 400, 312, 273, 208, 330)):
        dts += f'pll{i}: pll{i} {{ compatible = "fixed-clock"; #clock-cells = <0>; clock-frequency = <{mhz*1000000}>; }};\n'
    rails = ['dvfsrc-vscp', 'sshub-vcore', 'sshub-vsram']
    for i, name in enumerate(rails):
        uv = 750000 if i == 2 else 550000
        dts += f'''rail{i}: {name} {{ compatible = "regulator-fixed"; regulator-name = "{name}";
            regulator-min-microvolt = <{uv}>; regulator-max-microvolt = <{uv}>; }};\n'''
    dts += 'scp-dvfs {\n' + copy(DVFS, ['clocks', 'gpio-base', 'fmeter-clksys', 'ulposc-clksys',
                                         'scp-clk-ctrl', *(name + '-supply' for name in rails)])
    dts += 'clocks = <&mux ' + ' '.join(f'&pll{i}' for i in range(8)) + '>;\n'
    dts += 'fmeter-clksys = <&ctrl>; ulposc-clksys = <&osc>; scp-clk-ctrl = <&ctrl>;\n'
    dts += ''.join(f'{name}-supply = <&rail{i}>;\n' for i, name in enumerate(rails)) + '};\n'
    dts += 'scp@70100000 {\n' + copy(SCP, ['reg', 'interrupts'])
    regs = [int(v, 16) for v in get('-tx', merged, SCP, 'reg')]
    require(len(regs) == 112 and regs[:4] == [0, 0x10500000, 0, 0xc0000], 'wrong V908 memory layout')
    for i in range(1, len(regs), 4):
        require(0x10500000 <= regs[i] <= 0x107fffff, 'unsupported register offset')
        regs[i] = {1: 0x70100000, 13: 0x701c0000}.get(i, regs[i] - 0x10500000 + 0x72000000)
    dts += 'reg = <' + ' '.join(hex(n) for n in regs) + '>;\n'
    dts += 'interrupts = <' + ' '.join(f'0 {n} 4' for n in range(150, 157)) + '>;\n'
    dts += '};\n'
    require(get('-tx', merged, MAILBOX, 'reg') ==
            '0 107ff000 0 100 0 107ff100 0 4 0 107ff10c 0 4'.split(), 'wrong single-channel mailbox')
    omit = ['reg', 'interrupts'] + (['status'] if mailbox else [])
    dts += 'scp_audio_mbox@722ff000 {\n' + copy(MAILBOX, omit) + '''
        reg = <0 0x722ff000 0 0x100 0 0x722ff100 0 4 0 0x722ff10c 0 4>;
        interrupts = <0 157 4>;
    };
'''
    dts += 'snd_scp_audio {\n' + copy(AUDIO, ['status'] if audio else []) + '};\n};\n'
    tree = work / 'scp.dtb'
    subprocess.run(['dtc', '-q', '-I', 'dts', '-O', 'dtb', '-o', tree, '-'], input=dts.encode(), check=True)
    if spi != 137:
        subprocess.run(['fdtput', '-t', 'u', tree, '/spm@70030000', 'interrupts', '0', str(spi), '4'], check=True)
    for old, new, keys in [(SCP, '/scp@70100000', ['recv-table', 'send-table', 'scp-mem-tbl', 'memorydump',
                                                       'scp-feature-tbl', 'secure-dump', 'mbox-count', 'reg-names']),
                           (DVFS, '/scp-dvfs', ['dvfs-opp', 'clock-names', 'do-ulposc-cali', 'ulposc-cali-config',
                                                'ulposc-cali-target', 'scp-dvfs-disable', 'secure-access'])]:
        for key in keys:
            require(get('-tbx', merged, old, key) == get('-tbx', tree, new, key), 'changed ' + key)
    # SRAM loader descriptor and initial 250 MHz. The remote handles INFRA SET.
    registers = work / 'sram.bin'
    data = bytearray((fixture / 'sram.bin').read_bytes())
    struct.pack_into('<14I', data, 0x100004, 0x72000000, 0x10000, 0, 0, 0, 0, 0, 56, 0, 0, 0,
                     0x72010000, 0x10000, 0)
    struct.pack_into('<I', data, 0x1c0050, 250)
    registers.write_bytes(data)
    return tree, registers


PEER_BOOT = '''insmod /virt-scp.ko
test "$(cat /sys/module/virt_scp/parameters/replies)" = 3
test "$(cat /sys/module/virt_fmeter/parameters/samples)" -ge 24
test -e /sys/class/misc/scp/dev
test -e /sys/bus/platform/devices/70100000.scp/driver
test -e /sys/bus/platform/devices/scp-dvfs/driver
test -e /sys/bus/platform/devices/700e0000.infra/driver
grep MBOX_SCP_ISR /proc/interrupts
rmmod virt_scp
'''


def peer_files(probes, bundle, stage, rv=False, mailbox=False, speaker=False):
    tests = json.loads((probes / 'build.json').read_text())
    optional = {'virt-rv.ko': rv, 'virt-mailbox.ko': mailbox, 'virt-speaker.ko': speaker}
    require(tests['image'] == IMAGE_SHA and tests['ports'] == 'scp-test' and
            tests['kernel_symvers'] == digest(bundle / 'vmlinux.symvers') == SYM_SHA and
            tests['modules'].keys() - optional.keys() == {'virt-fmeter.ko', 'virt-scp.ko'} and
            all(n in tests['modules'] for n, needed in optional.items() if needed), 'wrong fixture')
    files = {n: probes / n for n in tests['modules'] if optional.get(n, True)}
    require(all(digest(f) == tests['modules'][n] and
                not any((stage / d / 'lib/modules' / n).exists() for d in ('vendor_boot', 'vendor_dlkm'))
                for n, f in files.items()), 'test changed or deployed in stage')
    return files


def execute(pair, bundle, stage, drm, trial, probes, merged, fixture, busybox, firmware, log, mode, llvm):
    board = json.loads((trial / 'build.json').read_text())
    require(board['image'] == digest(pair / 'Image') == IMAGE_SHA and
            board['kernel_symvers'] == SYM_SHA, 'wrong BSP')
    modules = {'mtk-scp-audio.ko', 'mtk-scp-audiocommon.ko', 'scp.ko', 'audio_ipi.ko'}
    board['modules'] = {n: h for n, h in board['modules'].items() if n in modules}
    root = 'mtk_scp_audiocommon' if mode == 'mailbox' else 'mtk_scp_audio'
    speaker = mode == 'speaker'
    rv = mode == 'rv' or speaker
    require(not rv or llvm, 'RV tests require both HAL clients')
    files, _ = closure(stage, drm, bundle, trial, board, [norm(SPM), root])
    # Keep the guest's checksums and HAL results separate from concurrent
    # serial printk output. Include the transcript on errors too.
    actions = '''set -eu
cd /lib/modules
exec 3>&1
exec >/tmp/checks
trap 'cat /tmp/checks >&3' EXIT
'''
    for path in list(files):
        name = Path(path).name
        if name == 'scp.ko':
            actions += 'insmod /virt-fmeter.ko\ninsmod scp.ko\n' + PEER_BOOT
        elif name == SPM:
            if mode == 'wrong-irq':
                actions += f'if insmod {SPM}; then exit 3; fi\nif grep -q spm-irq /proc/interrupts; then exit 4; fi\n'
            else:
                actions += f'insmod {SPM}\ngrep spm-irq /proc/interrupts\n'
        elif name == 'mtk-scp-audiocommon.ko' and mode == 'mailbox':
            actions += '''for pass in 1 2 3; do
    insmod mtk-scp-audiocommon.ko
    sha256sum /sys/kernel/btf/mtk_scp_audiocommon
    test -e /sys/bus/platform/devices/722ff000.scp_audio_mbox/driver
    grep audio_mailbox /proc/interrupts
    echo "$pass" >/sys/class/misc/scp_audio_ipi/audio_ipi_test
    insmod /virt-mailbox.ko
    rmmod virt_mailbox
    rmmod mtk_scp_audiocommon
    test ! -e /sys/class/misc/scp_audio_ipi
    test ! -e /sys/bus/platform/devices/722ff000.scp_audio_mbox/driver
    if grep -q audio_mailbox /proc/interrupts; then exit 12; fi
    echo RV-DETACH:$pass
done
'''
        elif name == 'audio_ipi.ko' and rv:
            actions += '''insmod /virt-rv.ko
insmod audio_ipi.ko
sha256sum /sys/kernel/btf/audio_ipi
key=$(cat /sys/class/misc/audio_ipi/dev)
mknod /dev/audio_ipi c ${key%:*} ${key#*:}
for bits in 32 64; do timeout 30 /client$bits rv; done
if rmmod audio_ipi; then exit 11; fi
'''
        elif name == 'audio_ipi.ko' and llvm:
            actions += '''for attempt in 1 2 3; do
    insmod audio_ipi.ko
    test -e /sys/class/misc/audio_ipi/dev
    rmmod audio_ipi
    test ! -e /sys/class/misc/audio_ipi/dev
    echo AUDIO-DETACH:$attempt
done
insmod audio_ipi.ko
sha256sum /sys/kernel/btf/audio_ipi
key=$(cat /sys/class/misc/audio_ipi/dev)
mknod /dev/audio_ipi c ${key%:*} ${key#*:}
for bits in 32 64; do timeout 30 /client$bits; done
'''
        elif name == 'mtk-scp-audio.ko' and speaker:
            actions += (HERE / 'ports/pcm_guest.sh').read_text() + '\n'
        elif name == 'mtk-scp-audio.ko':
            actions += '''for pass in 1 2 3; do
    insmod mtk-scp-audio.ko
    sha256sum /sys/kernel/btf/mtk_scp_audio
    test -d /sys/bus/platform/drivers/snd_scp_audio
    test ! -e /sys/bus/platform/devices/snd_scp_audio
    rmmod mtk_scp_audio
    test ! -e /sys/bus/platform/drivers/snd_scp_audio
    echo SCP-AUDIO:$pass
done
'''
        else:
            actions += 'insmod ' + name + '\n'
    if rv:
        actions += 'echo RV-IRQS:$(cat /sys/module/virt_rv/parameters/replies)\nrmmod virt_rv\n'
    files.update(peer_files(probes, bundle, stage, rv, mode == 'mailbox', speaker))
    count, errors = check_versions([REPORT['read_module'](f) for f in files.values()],
                                   read_symvers(bundle / 'vmlinux.symvers'))
    require(not errors, str(errors[:3]))
    with tempfile.TemporaryDirectory(dir=log.parent) as tmp:
        work = Path(tmp).resolve()
        if llvm:
            files.update({p.name: p for p in clients(llvm, work, HERE / 'ports/audio_client.c')})
        tree, registers = tree_file(fixture, merged, work, audio=speaker, spi=138 if mode == 'wrong-irq' else 137,
                                    mailbox=mode == 'mailbox' or rv)
        if speaker:
            files['pcm'] = work / 'pcm'
            subprocess.run(['aarch64-linux-gnu-gcc', '-Os', '-static', '-Wall', '-Wextra', '-Werror',
                            HERE / 'ports/pcm_client.c', '-o', files['pcm']], check=True)
            subprocess.run(['fdtput', tree, '/', 'x6833b,speaker-ram'], check=True)
        if rv:
            subprocess.run(['fdtput', tree, '/', 'x6833b,rv-ram'], check=True)
        if mode == 'mailbox':
            subprocess.run(['fdtput', tree, '/', 'x6833b,mailbox-ram'], check=True)
        remote = AudioRemote() if rv else Remote()
        text = guest.run(pair / 'Image', tree, busybox, actions, files, log, timeout=360,
                         registers=registers, firmware=firmware, ram_peer=remote)
    print(remote.verify(False))
    validate(text, mode)
    if mode == 'mailbox':
        payload = bytes(i ^ 0xa5 for i in range(112))
        expected = [(1, data) for i in (1, 2, 3) for data in (struct.pack('<I', i), payload)]
        require(remote.audio == expected and re.findall('^RV-DETACH:(.)$', text, re.M) == list('123') and
                text.count('VIRT-MBOX: accepted 112, rejected 113/240/241, channel and NULL') == 3 and
                text.count(board['split_btf']['mtk-scp-audiocommon.ko'] +
                           '  /sys/kernel/btf/mtk_scp_audiocommon\n') == 3, 'audio mailbox lifecycle failed')
        print('MT6789 mailbox: 3 probe, payload, IRQ and release cycles;', count, 'versions checked')
        return
    if rv:
        require(remote.regions == [((25600, 128), (25728, 128)), ((0, 0), (0, 0))] * 2 and
                re.findall('^RV-DMA:(.*)$', text, re.M) == ['32', '64'] and
                remote.acks >= 6 and f'RV-IRQS:{remote.acks}\n' in text and 'VIRT-RV: reply failed' not in text,
                f'RV DMA mismatch: {remote.regions}, {remote.acks} replies')
        print('RV:', len(remote.audio), 'requests;', remote.acks, 'ACKs via mailbox IRQ')
        if speaker:
            validate_speaker(text, remote.audio)
    else:
        require(not remote.audio, 'unexpected audio traffic with stock DT')
    if llvm:
        require((rv or re.findall('^AUDIO-DETACH:(.)$', text, re.M) == list('123')) and
                re.findall(r'^AUDIO-OK:(\d+) 33 scenes, 264 bytes, 223 rejected IDs$', text, re.M)
                == ['32', '64'] and 'AUDIO-FAIL' not in text and
                board['split_btf']['audio_ipi.ko'] + '  /sys/kernel/btf/audio_ipi\n' in text,
                'missing audio IPI HAL checks')
        print('Audio IPI: ARM32 and ARM64 HAL table, page boundaries, unavailable DSP and scene IDs OK')
    require(re.findall('^SCP-AUDIO:(.)$', text, re.M) == list('123') and
            text.count(board['split_btf']['mtk-scp-audio.ko'] + '  /sys/kernel/btf/mtk_scp_audio\n') == 3,
            'missing audio lifecycle checks')
    print(mode, len(files), 'objects,', count, 'versions checked')


def validate_speaker(text, traffic):
    for line in ('VIRT-PCM: busy pin preserved on probe failure',
                 'VIRT-PCM: last AFE buffer released after unbind'):
        require(text.count(line) == 1, 'missing probe rollback: ' + line)
    for line in ('VIRT-PCM: two 128-byte descriptors, three AFE routes, pool 102400',
                 'VIRT-PCM: IPI 42, wire scene 26, 1024 bytes consumed, five rejects',
                 'VIRT-PCM: closed, late IRQ ignored, pool restored',
                 'PCM-OK: 48000 Hz stereo S16_LE, 512 frames written, 256 consumed'):
        require(text.count(line) == 3, 'incomplete ALSA playback: ' + line)
    # These offsets are calculated from the unchanged 14 entries of scp-mem-tbl.
    # Two 128-byte descriptors each occupy one 256-byte genpool allocation.
    desc = [(5, 32, 0, struct.pack('<4Q', 0x73780a00, 0, 128, 0)),
            (6, 32, 0, struct.pack('<4Q', 0x73780b00, 0, 128, 0)), (26, 0, 0, b'')]
    address = struct.pack('<Q', 0x73780a00)
    play = [(1, 0, 0, b''), (4, 8, 0, address), (3, 8, 0, address), (10, 8, 0, address),
            (15, 1, 0, b''), (16, 1, 0, b''), (9, 1, 0, b''), (2, 0, 0, b'')]
    actual = [(msg, a, b, data) for scene, msg, a, b, data in traffic if scene == 26 and msg != 0x277d]
    require(actual == desc * 2 + (desc + play) * 3, f'unexpected PCM commands: {actual!r}')
    print('ASoC: three 48 kHz streams, 21 direct IRQs, busy pin and late AFE release verified')


def validate(text, mode):
    irqs = re.findall(r'^\s*\d+:((?:\s+\d+){8})\s+GICv3 185 Level\s+MBOX_SCP_ISR$', text, re.M)
    require(len(irqs) == 1 and sum(map(int, irqs[0].split())) == 4, 'expected four GIC mailbox interrupts')
    for line in ('VIRT-SCP: three oscillator cycles', 'VIRT-SCP: release after calibration and 26M request',
                 'VIRT-SCP: ready, 3 calibration replies via mailbox IRQ', 'ulposc calibration all done'):
        require(text.count(line) == 1, 'missing or repeated event ' + line)
    # This BusyBox tries finit_module then init_module on EPERM. The second
    # attempt also has to obtain and unwind the same IRQ without EBUSY.
    require(text.count('VIRT-SPM: IRQ 169 armed') == int(mode != 'wrong-irq') and
            text.count('ATF rejected SPM pending IRQ: -1') == (2 if mode == 'wrong-irq' else 0) and
            not re.search('scp_timeout_times|cali #[0-9]+ fail|IPI .*send fail|scp_awake_lock failed|'
                           'scp_dvfs.*failed|scp_dvfs.*error|image size ERROR|resource request failed|'
                           'scp_reousrce_dump|awake scp fail|logger initial fail|logger re-enable ret=-|'
                          'should not end here|wrong vcore voltage|wrong vsram voltage', text, re.I),
            'unexpected SCP or SPM failure')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for name in 'pair bundle stage drm trial probes merged fixture busybox firmware log'.split():
        parser.add_argument(name, type=Path)
    parser.add_argument('--mode', choices=('board', 'wrong-irq', 'mailbox', 'rv', 'speaker'), default='board')
    parser.add_argument('--llvm', type=Path, help='exercise both stock audio HAL layouts')
    execute(**vars(parser.parse_args()))
