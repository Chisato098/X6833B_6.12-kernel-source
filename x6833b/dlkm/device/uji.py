#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Uji vendor_dlkm dari RAM OrangeFox TEST9; hasil disimpan di PC."""
import argparse
import hashlib
from pathlib import Path
import re
import subprocess
import sys

HERE = Path(__file__).resolve().parent
SEND = ('uji.sh', 'probe', 'early.load', 'payload.sha256', 'modul.ram.gz')


def validate(folder):
    seen = set()
    for line in (folder / 'SHA256SUMS').read_text(encoding='ascii').splitlines():
        digest, name = line.split('  ', 1)
        if not re.fullmatch(r'[A-Za-z0-9][\w.\-]*', name) or name in seen:
            raise ValueError('Entri SHA256SUMS tidak valid.')
        seen.add(name)
        path = folder / name
        if path.is_symlink() or hashlib.sha256(path.read_bytes()).hexdigest() != digest:
            raise ValueError('Checksum tidak cocok: ' + name)
    if not set(SEND + ('ready.sh', 'uji.py')).issubset(seen):
        raise ValueError('Berkas uji tidak lengkap.')


def run(adb, result, modules=False):
    validate(HERE)
    with result.open('x', encoding='utf-8') as log:
        def shell(script):
            p = subprocess.run([adb, 'shell', '-T', 'sh', '-s'], input=script,
                               stdout=subprocess.PIPE, timeout=180)
            text = p.stdout.decode('utf-8', errors='replace').replace('\r\n', '\n')
            print(text, end='')
            log.write(text)
            log.flush()
            if p.returncode:
                raise ValueError('ADB atau pemeriksaan ponsel gagal. Lihat pesan STOP.')
            return text.strip().splitlines()

        ready = shell((HERE / 'ready.sh').read_bytes())
        if not ready or ready[-1] != 'status=TEST9_SIAP':
            raise ValueError('Perangkat belum siap.')
        directory = subprocess.check_output(
            [adb, 'shell', '-T', 'mktemp', '-d', '/tmp/x6833b-adb.XXXXXXXX'],
            timeout=15).decode('ascii').strip()
        if not re.fullmatch(r'/tmp/x6833b-adb\.[A-Za-z0-9]{8}', directory):
            raise ValueError('Folder sementara tidak valid.')
        try:
            for name in SEND:
                subprocess.run([adb, 'push', str(HERE / name), directory + '/' + name],
                               timeout=180, check=True)
            opt = ' --modul' if modules else ''
            lines = shell(f'exec sh {directory}/uji.sh{opt} 2>&1\n'.encode('ascii'))
            expected = 'status=DLKM_TEST2_MODUL_OK' if modules else 'status=DLKM_TEST2_FS_OK'
            if (not lines or lines[-1] != expected or any(l.startswith('STOP=') for l in lines)
                    or 'INDEX-PASS 158 modprobe -D' not in lines
                    or 'PAYLOAD-PASS 162 SHA256, private mount removed' not in lines
                    or (modules and 'MODULES-PASS 5 loaded and removed' not in lines)):
                raise ValueError('Uji tidak selesai.')
        finally:
            paths = [directory + '/' + name for name in SEND]
            subprocess.run([adb, 'shell', '-T', 'rm', '-f', *paths], timeout=20, check=True)
            subprocess.run([adb, 'shell', '-T', 'rmdir', directory], timeout=20, check=True)
    print('Uji selesai. Laporan:', result)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--adb', default='adb', help='Lokasi adb pada PC')
    parser.add_argument('--hasil', type=Path, help='Nama laporan baru')
    parser.add_argument('--modul', action='store_true',
                        help='Sesudah uji baca lulus, muat lalu lepas lima modul pustaka sementara.')
    args = parser.parse_args()
    try:
        name = 'dlkm-modul2.txt' if args.modul else 'dlkm-ram2.txt'
        run(args.adb, args.hasil or Path(name), args.modul)
    except FileExistsError:
        sys.exit('Laporan sudah ada. Simpan laporan lama, lalu gunakan --hasil nama-baru.txt.')
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        sys.exit(f'Gagal: {error}')
