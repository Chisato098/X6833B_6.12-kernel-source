#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the original and revised readiness filters in OrangeFox mksh and awk."""
import argparse
from pathlib import Path
import shlex
import tempfile

import fox_stage
import guest
from pair import IMAGE_SHA, REPACK, VENDOR_SHA, require, sha
import phone_guest

TEE = 'TEE is ready, version: t-base-MTK-A64O-Android-510a-V005-20211207_135001_33932_3a42b [fixture]'
WORLD = 'Start listening to secure world [fixture]'
STH = 'run: Start listening for request from STH2 [fixture]'
READY = 'Daemon running [fixture]'

# Each row is a synthetic snapshot of the same PID's main log. 1 = retry,
# 2 = reject immediately, 0 = ready. No device log or TEE service is needed.
CASES = [
    (1, ()), (1, (TEE,)), (1, (TEE, WORLD)), (1, (TEE, STH)), (1, (TEE, WORLD, STH)),
    (0, (TEE, WORLD, READY)), (0, (TEE, STH, READY)),
    (0, (TEE, WORLD, 'other status', STH, READY)), (0, (TEE, STH, WORLD, READY)),
    (2, (TEE, WORLD, WORLD, READY)), (2, (TEE, STH, STH, READY)),
    (2, (TEE, WORLD, STH, STH, READY)), (2, (TEE, WORLD, STH, WORLD, READY)),
    (2, (TEE, WORLD, READY, STH)), (2, (TEE, STH, READY, WORLD)),
    (2, (TEE, READY, WORLD)), (2, (WORLD, TEE, STH, READY)), (2, (STH, READY)),
    (2, (TEE, TEE, WORLD, READY)), (2, (TEE, STH, READY, READY)),
    (2, (TEE.replace('510a', 'unknown'), WORLD, READY)),
    (2, (TEE, WORLD, READY, 'Enable sfs reformat')), (2, (TEE, 'SFS reformat enabled', STH, READY)),
    (2, (TEE, WORLD, STH, 'opening admin device', READY)),
    (2, (TEE, 'run: Start listening for request from STH20', READY)),
    (2, (TEE, 'error: ' + WORLD, READY)), (2, (TEE, 'Start listening to secure worlds', READY)),
]


def function(stage):
    text = stage.decode()
    start = text.index('daemon_ready() {')
    return text[start:text.index('\n}', start) + 2]


def test_script(original, revised):
    require(fox_stage.update(original) == revised, 'unexpected OrangeFox change')
    # Supply only the process and log inputs; run the exact shell function
    # extracted from the ramdisk, including the original logcat arguments.
    text = '''set -o pipefail
live_pid() {
    [ "$*" = 'mobicore /vendor/bin/mcDriverDaemon' ] && [ "$live" = yes ] || return 1
    echo 702
}
logcat() {
    [ "$*" = '-d -b main -v raw --pid=702 -s TeeMcDaemon:I' ] || return 23
    printf '%s\\n' "$messages"
    return "$logger"
}
check() {
    messages=$2
    live=${3:-yes}
    logger=${4:-0}
    daemon_ready
    rc=$?
    if [ "$rc" != "$1" ]; then echo "FOX-FAIL case=$count got=$rc expected=$1"; exit 1; fi
    count=$((count + 1))
}
count=0
'''
    sample = shlex.quote('\n'.join((TEE, WORLD, STH, READY)))
    text += function(original) + '\ncheck 2 ' + sample + '\necho FOX-OLD:dual-rejected\n'
    text += function(revised) + '\n'
    for status, lines in CASES:
        text += f'check {status} ' + shlex.quote('\n'.join(lines)) + '\n'
    text += f'check 1 {sample} no\ncheck 7 {sample} yes 7\necho FOX-CHECKS:$count\n'
    return text


def checks(work, original, revised):
    path = work / 'fox-checks'
    path.write_text(test_script(original, revised))
    return {'fox-checks': path}, ('ln -s toybox /system/bin/printf\n'
                                  'PATH=/system/bin /system/bin/sh /fox-checks\n')


def validate(text):
    require(text.count('FOX-OLD:dual-rejected\n') == 1 and 'FOX-FAIL' not in text and
            text.count(f'FOX-CHECKS:{len(CASES) + 3}\n') == 1, 'missing recovery filter tests')


def execute(boot, test9, pair, fixture, busybox, log):
    require(sha(test9.read_bytes()) == VENDOR_SHA and sha((pair / 'Image').read_bytes()) == IMAGE_SHA,
            'expected the original board inputs')
    original = REPACK['unpack'](test9.read_bytes())[0]['fox-stage'][1]
    with tempfile.TemporaryDirectory(dir=log.parent) as tmp:
        work = Path(tmp)
        files, setup = phone_guest.recovery_files(boot, test9, None, work, early=False)
        inputs, script = checks(work, original, fox_stage.update(original))
        setup += 'cp /system/etc/ld.config.txt /linkerconfig/ld.config.txt\nexport LD_LIBRARY_PATH=/system/lib64\n'
        text = guest.run(pair / 'Image', fixture / 'lab.dtb', busybox, setup + script,
                         files | inputs, log, firmware=pair / 'tfa.bin', registers=fixture / 'sram.bin')
    validate(text)
    print(f'OrangeFox mksh/awk: TEST9 control and {len(CASES) + 2} readiness checks passed')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ('boot', 'test9', 'pair', 'fixture', 'busybox', 'log'):
        parser.add_argument(arg, type=Path)
    execute(**vars(parser.parse_args()))
