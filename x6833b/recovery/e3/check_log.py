#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Reject partial/false-positive combined QEMU fixture reports."""
import argparse
import json
from pathlib import Path
import re


VOLUMES = {
    'stock': {'vendor', 'vendor_dlkm', 'odm_dlkm', 'metadata', 'persist', 'tranfs'},
    'mixed': {'vendor', 'vendor_dlkm', 'odm_dlkm', 'metadata', 'persist', 'tranfs',
              'tr_product', 'tr_theme'},
    'absent': {'vendor', 'metadata', 'persist', 'tranfs'},
}


def has_kernel_failure(output):
    # BUG is a diagnostic token, not a substring of userspace's "I:DEBUG:".
    # Keep matching diagnostics wherever they appear, including raw kernel
    # lines without timestamps and module-prefixed loader errors.
    return re.search(r'Kernel panic|\bBUG:|Oops:|WARNING: CPU|Unknown symbol|'
                     r'disagrees about version', output) is not None


def verify(output, fixture, layout):
    lines = output.splitlines()
    automatic, optional = fixture['automatic'], fixture['optional']
    required = [
        f'BOOT-TEST E3 combined preflight automatic={automatic} optional=0 heaps=4 zram=lz4',
        'BOOT-TEST E3 private recovery namespace', 'BOOT-TEST E3 menu done',
        'BOOT-TEST E3 result=0',
        f'BOOT-TEST E3 combined automatic={automatic} optional={optional} loaded={automatic+optional+1}',
        'BOOT-TEST E3 combined result=0', 'X6833B-QEMU done',
    ]
    if any(lines.count(line) != 1 for line in required):
        raise ValueError('missing, duplicated or inconsistent combined test phase')
    positions = [lines.index(line) for line in required]
    if positions != sorted(positions):
        raise ValueError('combined test phases are out of order')
    tested = verify_mounts(output, layout)
    return {'layout': layout, 'automatic': automatic, 'optional': optional,
            'test_only_display_modules': 1, 'volumes': tested, 'result': 0,
            'physical_validation': False, 'oem_authentication_tested': False,
            'default_adb_namespace_tested': False}


def verify_mounts(output, layout):
    """Shared strict checks, without attributing one fixture's module count to another."""
    lines = output.splitlines()
    if has_kernel_failure(output) or re.search(
            r'RESIDUAL |BOOT-TEST E3 (?:combined )?FAIL', output):
        raise ValueError('kernel, module or mount test failure')
    if re.search(r'^BOOT-TEST E3[^\n]*\b(?:result|errors)=(?!0(?:\s|$))', output, re.MULTILINE):
        raise ValueError('nonzero combined test result')
    tested = re.findall(r'^BOOT-TEST E3 volume /(\S+) errors=0$', output, re.MULTILINE)
    if len(tested) != len(set(tested)) or set(tested) != VOLUMES[layout]:
        raise ValueError('missing, extra or duplicated tested volumes')
    mounted = re.findall(r'^BOOT-TEST E3 mount /(\S+) value=RAM_(\S+)$', output, re.MULTILINE)
    if sorted(mounted) != sorted((name, name) for name in tested):
        raise ValueError('volume sentinel results differ')
    mountinfo = []
    for line in lines:
        if not line.startswith('MINFO '):
            continue
        fields = line.split()
        try:
            separator = fields.index('-')
            if (fields[6].split(',')[0] != 'ro' or
                    fields[separator+1] not in ('ext4', 'erofs') or
                    (fields[separator+1] == 'ext4' and
                     'norecovery' not in fields[separator+3].split(','))):
                raise ValueError('mountinfo is writable or permits ext4 journal replay')
            mountinfo.append(fields[5].removeprefix('/'))
        except (IndexError, ValueError) as error:
            raise ValueError('invalid read-only mountinfo') from error
    if sorted(mountinfo) != sorted(tested):
        raise ValueError('read-only mountinfo does not cover the tested volumes')
    return sorted(tested)


def verify_mount_candidate(output, layout):
    lines = output.splitlines()
    required = ['BOOT-TEST E3 private recovery namespace', 'BOOT-TEST E3 publish ready',
                'BOOT-TEST E3 menu done', 'BOOT-TEST E3 result=0',
                'BOOT-TEST E3-Mount hashes=107',
                'BOOT-TEST E3-Mount status=GUI authentication=untested', 'X6833B-QEMU done']
    if any(lines.count(line) != 1 for line in required):
        raise ValueError('missing or duplicated E3-Mount test phase')
    positions = [lines.index(line) for line in required]
    if positions != sorted(positions):
        raise ValueError('E3-Mount test phases are out of order')
    return {'layout': layout, 'volumes': verify_mounts(output, layout),
            'unchanged_module_records': 107, 'result': 0,
            'physical_validation': False, 'oem_authentication_tested': False}


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('log', type=Path)
    parser.add_argument('fixture', type=Path)
    parser.add_argument('layout', choices=VOLUMES)
    args = parser.parse_args()
    print(json.dumps(verify(args.log.read_text(), json.loads(args.fixture.read_text()), args.layout), indent=2))
