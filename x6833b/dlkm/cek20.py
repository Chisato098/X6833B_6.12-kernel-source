#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Build a standalone read-only OrangeFox report. Leave both ramdisks untouched."""
import argparse
from pathlib import Path
import subprocess

from display_image import TEST19, TEST21
from fox_report import TEST20
from pair import HERE, REPACK, require, sha

ORIGINAL = '60388ec01e74102118850442eb0c8df6f2376c22ad8eb755947b95d791bf24d3'
DTBO = 'b911821de31ba2622dd3668b442d3bb0dd3e3423ef1cf1b26ecd0cf579c7b4f5'
NODE = '/soc/dispsys_config@14000000'
NAMES = 'd83e08b12901500766bd2fb6c76808b82c51fd6db999378570054391e24cb2fd'
PQ = 'c78729487f86e8f3559526115b8f646452608c07171a50dccc54f3a2c448a8f8'
RELAY = '3e8b039a0325416151dc86897b172a6186d2010a8b72f95353e161e7da41a1bc'


def build(original):
    require(sha(original) == ORIGINAL, 'expected the TEST19 /cek11')
    extra = (HERE / 'cek20-dt.sh').read_text()
    for key, value in [('DTBO', DTBO), ('NODE', NODE), ('NAMES', NAMES), ('PQ', PQ), ('RELAY', RELAY)]:
        require(extra.count('@' + key + '@') == 1, 'unexpected DT field')
        extra = extra.replace('@' + key + '@', value)
    # Keep the board checks and pstore counters. This version never opens /data.
    script = original.decode().split('# Only inspect existing Android system records.')[0]
    changes = [('sh /cek11', 'sh /tmp/cek20.sh'), ('TEST17 / OrangeFox', 'CEK20 / OrangeFox'),
               ('case "$dlkm" in', f'case "$dlkm" in\n    {TEST20}) match=TEST20 ;;'),
               ('policy=/vendor_root/', extra + '\npolicy=/vendor_root/'),
               ('        /vcu ipi [13]', r'''        /X6833B VCU: INIT bytes=28 legacy=1$/ {legacy++}
        /X6833B VCU: INIT bytes=[0-9]+ legacy=0$/ {native++}
        /X6833B VCU: stale query channel=[13] bytes=(24|32|40)$/ {stale++}
        /vcu ipi [13]'''),
               ('             if (vcu || anim', '''             print "VCU lama/baru/ditolak=" legacy+0 "/" native+0 "/" stale+0
             if (vcu || anim''')]
    for before, after in changes:
        require(script.count(before) == 1, 'missing recovery section')
        script = script.replace(before, after)
    return script.encode()


def fixtures(work, tree, dtbo):
    require(sha(dtbo.read_bytes()) == DTBO, 'use stock V753 dtbo.img')
    files = {'dtbo.img': dtbo}
    for key, expected in [('helper-name', NAMES), ('helper-value', RELAY)]:
        cells = subprocess.check_output(['fdtget', '-t', 'bx', tree, NODE, key], text=True)
        raw = bytes(int(b, 16) for b in cells.split())
        require(sha(raw) == expected, 'expected TEST19 helper table')
        files[key] = work / key
        files[key].write_bytes(raw)
    names = files['helper-name'].read_bytes().split(b'\0')
    idx = 4 * names.index(b'MTK_DRM_OPT_USE_PQ')
    values = bytearray(files['helper-value'].read_bytes())
    values[idx:idx+4] = (1).to_bytes(4, 'big')
    require(sha(values) == PQ, 'unexpected PQ control table')
    files['helper-value-pq'] = work / 'helper-value-pq'
    files['helper-value-pq'].write_bytes(values)
    return files


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('vendor_boot', type=Path)
    parser.add_argument('output', type=Path)
    args = parser.parse_args()
    data = args.vendor_boot.read_bytes()
    require(sha(data) in (TEST19, TEST21), 'expected TEST19 or TEST21 vendor_boot')
    report = build(REPACK['unpack'](data)[0]['cek11'][1])
    with args.output.open('xb') as dest:
        dest.write(report)
    print(sha(report), args.output)
