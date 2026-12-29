#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Pack and read back one raw 115SP08 X6833B vendor_dlkm. No host mounts."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

DISK_SIZE = 37847040
FS_SIZE = 37167104
FEC_OFFSET = 37462016
UUID = 'f0c784ba-fb6d-5dc1-a34a-5b3347f5ca9c'
SEED = '54d5c9d7-f820-5ea4-aca3-ed83537b0758'
EPOCH = '1230768000'
SALT = '75fed89f9efca2abfba5a162fa9220e3ad18463552659dd246ed97f218e5afea'
STOCK = '5d3e6254fc45573d588ec38d8bb32ff058d97af87dc304a6215b014a13589b22'
FEATURES = 'ext_attr dir_index filetype extent sparse_super large_file huge_file uninit_bg dir_nlink extra_isize'
PROP = ('com.android.build.vendor_dlkm.fingerprint:alps/hal_mgvi_64_nfc_armv82/'
        'mgvi_64_nfc_armv82:12/SP1A.210812.016/768486:user/dev-keys')


def require(ok, msg):
    if not ok:
        raise ValueError(msg)


def sha(p):
    with p.open('rb') as f:
        return hashlib.file_digest(f, 'sha256').hexdigest()


def run(*cmd, commands=None):
    p = subprocess.run(cmd, input=commands, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if p.returncode:
        raise ValueError(f'{cmd[0]} failed with {p.returncode}: {p.stdout[-3600:]}')
    return p.stdout


def paths():
    tree = Path('tree')
    require(tree.is_dir() and not tree.is_symlink(), 'no staging tree')
    entries = sorted(tree.rglob('*'))
    require(all(not p.is_symlink() and re.fullmatch(r'[a-zA-Z0-9._+/-]+', str(p)) for p in entries),
            'unsafe paths in tree')
    require({str(p) for p in entries if p.is_dir()} == {'tree/etc', 'tree/lib', 'tree/lib/modules'},
            'unexpected directory')
    files = [p for p in entries if p.is_file()]
    require(len(files)+3 == len(entries) and len(entries)+11 <= 240, 'file/inode limit')
    return files


def label(name):
    typ = 'vendor_configs_file' if name == '/etc' or name.startswith('/etc/') else 'vendor_file'
    return f'u:object_r:{typ}:s0'


def attrs(files):
    a = {'/': '0755', '/lost+found': '0700', '/etc': '0755', '/lib': '0755', '/lib/modules': '0755'}
    a.update({'/'+str(p.relative_to('tree')): '0644' for p in files})
    return a


def create(image, files):
    require(not image.exists() and not image.is_symlink(), 'image exists; choose a new output directory')
    with image.open('xb') as f:
        f.truncate(FS_SIZE)
    log = run('mke2fs', '-q', '-F', '-t', 'ext4', '-b', '4096', '-I', '256', '-N', '240', '-m', '0',
              '-U', UUID, '-O', 'none,'+FEATURES.replace(' ', ','), '-E',
              'lazy_itable_init=0,root_owner=0:0,hash_seed='+SEED, '-L', 'vendor_dlkm',
              '-M', '/vendor_dlkm', image, str(FS_SIZE//4096))
    commands = ['set_current_time @'+EPOCH, 'ssv flags 1', 'mkdir /etc', 'mkdir /lib', 'mkdir /lib/modules']
    for p in files:
        commands.append(f'write {p} /{p.relative_to("tree")}')
    for name, mode in attrs(files).items():
        full = '0100644' if mode == '0644' else '04'+mode
        commands += [f'sif {name} uid 0', f'sif {name} gid 0', f'sif {name} mode {full}',
                     f'ea_set {name} security.selinux "{label(name)}\\000"']
        for field in ('ctime', 'atime', 'mtime', 'crtime'):
            commands.append(f'sif {name} {field} @{EPOCH}')
    log += run('debugfs', '-w', '-f', '-', image, commands='\n'.join(commands)+'\n')
    Path('populate.log').write_text(log)
    require(log.count('Allocated inode:') == len(files) and not re.search('Could not|File not found|error|failed|Usage:', log),
            'populate error; see populate.log')
    require(image.stat().st_size == FS_SIZE, 'wrong ext4 size')


def readback(image, files):
    out = run('e2fsck', '-f', '-n', image)
    Path('e2fsck.txt').write_text(out)
    print(out.strip())
    text = run('dumpe2fs', '-h', image)
    Path('ext4.txt').write_text(text)
    fields = {a.strip(): b.strip() for a,b in (l.split(':',1) for l in text.splitlines() if ':' in l)}
    for k, v in {'Filesystem UUID':UUID, 'Filesystem features':FEATURES, 'Filesystem state':'clean',
                 'Filesystem flags':'signed_directory_hash', 'Block count':str(FS_SIZE//4096), 'Block size':'4096',
                 'Inode count':'240', 'Directory Hash Seed':SEED, 'Filesystem volume name':'vendor_dlkm',
                 'Free inodes':str(240-14-len(files))}.items():
        require(fields.get(k)==v, f'{k}: expected {v}, got {fields.get(k)}')
    attr = attrs(files)
    with tempfile.TemporaryDirectory(dir='.', prefix='readback-') as t:
        dest = Path(t)
        commands = ['stat '+p for p in attr]
        for p in files:
            rel = p.relative_to('tree')
            (dest/rel).parent.mkdir(parents=True, exist_ok=True)
            commands.append(f'dump /{rel} {dest/rel}')
        log = run('debugfs', '-f', '-', image, commands='\n'.join(commands)+'\n')
        stats = [v.split('\n',1) for v in log.split('debugfs: stat ')[1:]]
        require(len(stats) == len(attr), 'failed to read all inode attributes')
        for path, meta in stats:
            mode = attr[path]
            typ = 'regular' if mode=='0644' else 'directory'
            require(re.search(r'Type: '+typ+r'\s+Mode:\s+'+mode+r'\b',meta) and
                    re.search(r'User:\s+0\s+Group:\s+0\b',meta) and
                    f'security.selinux ({len(label(path))+1}) = "{label(path)}\\000"' in meta,
                    f'{path}: wrong file type, owner, mode or SELinux label')
        for p in files:
            require(sha(p)==sha(dest/p.relative_to('tree')), f'ext4 readback mismatch: {p}')
        print(f'Ext4: {len(files)} file digests, {len(attr)} SELinux labels and modes verified, '
              f'{fields["Free blocks"]} blocks free')
    return int(fields['Free blocks'])


def avb(image, avbtool, add):
    cmd = [sys.executable, str(avbtool)]
    if add:
        args = [*cmd, 'add_hashtree_footer', '--partition_size', str(DISK_SIZE), '--partition_name',
                'vendor_dlkm', '--hash_algorithm', 'sha256', '--fec_num_roots', '2', '--algorithm', 'NONE']
        require(int(run(*args, '--calc_max_image_size')) == FS_SIZE, 'AVB/FEC geometry mismatch')
        run(*args, '--image', image, '--salt', SALT, '--prop', PROP,
            '--prop', 'com.android.build.vendor_dlkm.os_version:12')
    require(image.is_file() and not image.is_symlink() and image.stat().st_size==DISK_SIZE, 'wrong partition size')
    info = run(*cmd, 'info_image', '--image', image)
    Path('avb-info.txt').write_text(info)
    for k, v in {'Original image size':str(FS_SIZE)+' bytes','Algorithm':'NONE','Partition Name':'vendor_dlkm',
                 'Hash Algorithm':'sha256','Tree Offset':str(FS_SIZE), 'Tree Size':'294912 bytes',
                 'FEC num roots':'2', 'FEC offset':str(FEC_OFFSET),'FEC size':'303104 bytes',
                 'VBMeta offset':'37765120','Salt':SALT}.items():
        require(re.search(r'^\s*'+re.escape(k)+r':\s+'+re.escape(v)+r'\s*$',info,re.M), 'wrong AVB field: '+k)
    result = run(*cmd,'verify_image','--image',image) + run('fec','--check',image,str(FEC_OFFSET))
    print(result.strip())
    Path('verified.txt').write_text(result)
    return re.search(r'Root Digest:\s+([0-9a-f]{64})',info)[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('directory', type=Path)
    parser.add_argument('--avbtool', type=Path, required=True)
    parser.add_argument('--verify', action='store_true')
    args = parser.parse_args()
    avbtool = args.avbtool.resolve(strict=True)
    os.environ.update(TZ='UTC', LC_ALL='C', E2FSPROGS_FAKE_TIME=EPOCH)
    os.chdir(args.directory)
    report = json.loads(Path('report.json').read_text())
    require(report['stock_sha256']==STOCK, 'target is not the expected stock partition')
    files = paths()
    require({p.name:sha(p) for p in files if p.suffix=='.ko'} ==
            {n:v['sha256'] for n,v in report['modules'].items()}, 'changed KO files')
    require(sum((p.stat().st_size+4095)//4096 for p in files)+28 <= FS_SIZE//4096, 'insufficient ext4 space')
    img = Path('vendor_dlkm.img')
    if not args.verify:
        create(img, files)
    root = avb(img, avbtool, not args.verify)
    free = readback(img, files)
    checksum = sha(img)
    manifest = f'{checksum}  {img}\n'
    if args.verify:
        require(Path('SHA256SUMS').read_text() == manifest, 'digest changed')
    else:
        Path('SHA256SUMS').write_text(manifest)
        report.update(image_sha256=checksum, bytes=DISK_SIZE, ext4_free_blocks=free, avb_root=root,
                      avb_algorithm='NONE', fec_roots=2, verified_files=len(files))
        Path('report.json').write_text(json.dumps(report,indent=2)+'\n')
    print(manifest.strip())


if __name__=='__main__':
    main()
