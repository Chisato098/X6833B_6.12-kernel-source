#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Periksa OrangeFox TEST9 melalui ADB; salin hanya kernel bila diminta."""
import argparse
import gzip
import hashlib
import io
from pathlib import Path
import re
import struct
import subprocess
import sys
import zipfile
import zlib

HERE = Path(__file__).resolve().parent
BOOT = '/dev/block/by-name/boot_a'
ID = '79ccd7a1bd7024a859a16a5a68693f6c9b298723'
RELEASE = '6.12.121-android16-7-4k-x6833b-bsp'
REFERENCE = '1453369addb1d701dfb27df0476840e66f1ac2bad412d39635fc922691ccc3d0'
VENDOR_BOOT = 'e431b3cdcef11b0bf2ca5ffd4a8811f368768e58456aa923f437bb449c1e421d'
NOTE = struct.pack('<III4s', 4, 20, 3, b'GNU\0') + bytes.fromhex(ID)
LIMIT = 96 << 20


def require(ok, message):
    if not ok:
        raise ValueError(message)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def parse(text):
    lines = text.strip().splitlines()
    require(lines and lines[-1] == 'status=TEST9_TERVERIFIKASI', 'Pemeriksaan TEST9 belum lulus.')
    fields = {}
    for line in lines:
        k, sep, v = line.partition('=')
        require(sep and k not in fields and re.fullmatch(r'[a-z0-9_]+', k) and
                re.fullmatch(r'[A-Za-z0-9_.+-]+', v), 'Laporan tidak valid.')
        fields[k] = v
    require(fields.get('slot') == '_a' and fields.get('kernel_id') == ID and
            fields.get('release') == RELEASE, 'Identitas kernel tidak sesuai.')
    require(re.fullmatch('[0-9a-f]{64}', fields.get('boot_a_sha256', '')), 'Hash boot tidak terbaca.')
    require(fields.get('vendor_boot_a_sha256') == VENDOR_BOOT, 'Hash vendor_boot berbeda dari TEST9.')
    return fields


def kernel_size(header):
    require(len(header) == 4096 and header[:8] == b'ANDROID!', 'Header boot tidak terbaca.')
    kernel, ramdisk, _, size = struct.unpack_from('<4I', header, 8)
    require(size == 1584 and struct.unpack_from('<I', header, 40)[0] == 4,
            'Perlu header Android boot v4.')
    require((1 << 20) <= kernel <= (48 << 20) and
            4096 + ((kernel + 4095) & ~4095) + ((ramdisk + 4095) & ~4095) <= (64 << 20),
            'Ukuran kernel atau ramdisk tidak valid.')
    return kernel


def verify_image(payload, fields):
    with gzip.GzipFile(fileobj=io.BytesIO(payload)) as gz:
        image = gz.read(LIMIT + 1)
    require(len(image) <= LIMIT and image[56:60] == b'ARM\x64' and
            ('Linux version ' + RELEASE + ' ').encode() in image and image.count(NOTE) == 1,
            'Image tidak sesuai dengan kernel TEST9 yang berjalan.')
    if 'btf_sha256' in fields:
        hits = 0
        for tag in re.finditer(b'\x9f\xeb\x01\0\x18\0\0\0', image):
            at = tag.start()
            if at + 24 > len(image):
                continue
            start, length = struct.unpack_from('<II', image, at + 16)
            end = at + 24 + start + length
            if end <= len(image) and sha(image[at:end]) == fields['btf_sha256']:
                hits += 1
        require(hits == 1, 'BTF di boot berbeda dari kernel yang berjalan.')
    return sha(image)


def collect(adb, out, kernel):
    out.mkdir(mode=0o700)
    script = (HERE / 'cek.sh').read_text(encoding='ascii').encode('ascii')
    process = subprocess.run([adb, 'shell', '-T', 'sh', '-s'], input=script,
                             stdout=subprocess.PIPE, timeout=120)
    text = process.stdout.decode('ascii').replace('\r\n', '\n')
    print(text, end='')
    (out / 'cek.txt').write_bytes(text.encode('ascii'))
    require(process.returncode == 0, 'Periksa koneksi ADB dan baris STOP pada cek.txt.')
    fields = parse(text)
    if fields['boot_a_sha256'] != REFERENCE:
        print('Hash boot berbeda dari referensi E1/E2. Jangan flash. ID kernel akan diperiksa terpisah.')
    if not kernel:
        return

    def read(command):
        return subprocess.check_output([adb, 'exec-out', command], timeout=120)

    header = read(f'dd if={BOOT} bs=4096 count=1 2>/dev/null')
    n = kernel_size(header)
    blocks = (n + 4095) // 4096
    # End at the last page of the kernel. The ramdisk starts on the next page.
    raw = read(f'dd if={BOOT} bs=4096 skip=1 count={blocks} 2>/dev/null')
    require(len(raw) == blocks * 4096, 'Salinan kernel terpotong.')
    payload = raw[:n]
    image_hash = verify_image(payload, fields)
    check = read(f'sha256sum {BOOT}').decode('ascii').split()
    require(check == [fields['boot_a_sha256'], BOOT], 'Partisi boot berubah selama pengecekan.')
    text += f'Image_sha256={image_hash}\nImage_gz_sha256={sha(payload)}\n'
    dest = out / 'kernel-test9.zip'
    with zipfile.ZipFile(dest, 'x') as archive:
        archive.writestr('cek.txt', text.encode('ascii'))
        archive.writestr('Image.gz', payload)
    with zipfile.ZipFile(dest) as archive:
        require(archive.testzip() is None and archive.read('Image.gz') == payload, 'ZIP rusak.')
    print('Salinan kernel tersimpan di PC:', dest)
    print('SHA256 ZIP:', sha(dest.read_bytes()))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--adb', default='adb', help='Lokasi adb di PC')
    parser.add_argument('--kernel', action='store_true', help='Simpan Image.gz dan cek.txt pada PC')
    parser.add_argument('--out', type=Path, default=Path('hasil-test9'), help='Folder baru di PC')
    args = parser.parse_args()
    try:
        collect(args.adb, args.out, args.kernel)
    except (ValueError, EOFError, OSError, subprocess.SubprocessError, struct.error,
            zlib.error, zipfile.BadZipFile) as error:
        sys.exit(f'Gagal: {error}')
