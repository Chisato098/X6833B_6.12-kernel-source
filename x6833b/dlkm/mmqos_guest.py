#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Exercise Linux OF supplier parsing on MT6789 interconnect tuples, without MMIO."""
import argparse
from collections import Counter
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

import guest
from pair import require

PROVIDER = '/soc/interconnect'
# Path, first port as seen in the phone's OF diagnostic, and pair count.
PORTS = {
    '/ktf-mmdvfs-test': (262146, 3), '/soc/dispsys_config@14000000': (196631, 1),
    '/soc/disp_ovl0@14005000': (262146, 3), '/soc/disp_ovl0_2l@14006000': (262177, 3),
    '/soc/disp_rdma0@14007000': (262178, 2), '/soc/vdec-fmt@16080000': (262284, 2),
    '/soc/jpgenc@17030000': (262377, 4), '/soc/vdec@16000000': (262272, 13),
    '/soc/venc@17000000': (262368, 10), '/soc/mdp@1f000000': (262208, 18),
}


def cells(tree, node, key):
    raw = subprocess.check_output(['fdtget', '-tu', tree, node, key], text=True)
    return [int(n) for n in raw.split()]


def paths(tree, control):
    props = subprocess.check_output(['fdtget', '-p', tree, PROVIDER], text=True).split()
    require(('#interconnect-cells' in props) != control and
            cells(tree, PROVIDER, '#mtk-interconnect-cells') == [1] and
            (control or cells(tree, PROVIDER, '#interconnect-cells') == [1]), 'wrong MMQoS counts')
    handle, = cells(tree, PROVIDER, 'phandle')
    result = {}
    for node, (first, count) in PORTS.items():
        data = cells(tree, node, 'interconnects')
        require(len(data) == 4 * count and data[1] == first and data[::2] == [handle] * (2 * count)
                and data[3::4] == [0x10000] * count, 'unexpected interconnects: ' + node)
        result[node] = data[1::2]
    return result


def fixture(tree, control, virt, output):
    # Never copy a compatible, interrupt, clock or hardware resource from the board.
    ports = paths(tree, control)
    shutil.copyfile(virt, output)

    def put(*args):
        subprocess.run(['fdtput', *args], check=True)

    put('-c', output, '/soc')
    put('-ts', output, '/soc', 'compatible', 'simple-bus')
    for node in [PROVIDER, *ports]:
        put('-c', output, node)
        put('-ts', output, node, 'compatible', 'x6833b,lab-icc')
    put('-tx', output, PROVIDER, 'phandle', '6833')
    for key in ('#mtk-interconnect-cells', '#interconnect-cells'):
        if not control or key.startswith('#mtk-'):
            put('-tu', output, PROVIDER, key, *map(str, cells(tree, PROVIDER, key)))
    for node, ids in ports.items():
        put('-tu', output, node, 'interconnects', *(v for n in ids for v in (str(0x6833), str(n))))
    require(paths(output, control) == ports, 'fixture changed MMQoS port IDs')
    return ports


def validate(text, control):
    events = re.findall(r'OF: (/[^:]+): could not find phandle (\d+)', text)
    expected = [(node, str(port)) for node, (port, _) in PORTS.items()] if control else []
    require(Counter(events) == Counter(expected) and 'could not get #interconnect-cells' not in text,
            'unexpected OF result: ' + str(events))


def execute(pair, virt, busybox, before, after, output):
    output.mkdir()
    with tempfile.TemporaryDirectory(dir=output) as tmp:
        ports = paths(before, True)
        for tree, control, name in ((before, True, 'control'), (after, False, 'fixed')):
            dtb = Path(tmp) / (name + '.dtb')
            require(fixture(tree, control, virt / 'lab.dtb', dtb) == ports, 'changed port IDs')
            script = 'set -eu\n' + ''.join(f'test -f /proc/device-tree{n}/interconnects\n' for n in ports)
            text = guest.run(pair / 'Image', dtb, busybox, script, {}, output / (name + '.log'),
                             registers=virt / 'sram.bin', firmware=pair / 'tfa.bin')
            validate(text, control)
            print(name, 'OF phandle errors:', text.count('could not find phandle'), flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ('pair', 'virt', 'busybox', 'before', 'after', 'output'):
        parser.add_argument(arg, type=Path)
    execute(**vars(parser.parse_args()))
