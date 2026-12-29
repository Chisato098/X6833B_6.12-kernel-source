#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""QEMU-only test of a verified X6833B pair and DLKM. Never opens host disks."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import selectors
import shutil
import stat
import subprocess
import tempfile
import time

HERE = Path(__file__).resolve().parent
RELEASE = '6.12.121-android16-7-4k-x6833b-bsp'
KERNEL = 'afcdb9059cdcca6dffae65237cb3f2d8d3ff466920c6ecadc57567aa554e9d2d'
E31_KERNEL = '29933aa28f70b02f7f925c7df77f962c02491df83d95137ebc3d2dd93590f089'


def digest(p):
    if not p.is_file():
        raise ValueError(str(p))
    with p.open('rb') as f:
        return hashlib.file_digest(f,'sha256').hexdigest()


def names(p):
    rows = p.read_text().splitlines()
    if len(set(rows))!=len(rows) or not all(re.fullmatch(r'[A-Za-z0-9_+.-]+\.ko', s) for s in rows):
        raise ValueError(f'invalid module list: {p}')
    return rows


def initrd(work, args, early, second, late):
    lines = [f'static const int use_toolbox = {int(not args.direct)};']
    for var, files, base in [('early',early,'/lib/modules/'), ('second',second,'/vendor/lib/modules/'),
                             ('late',late,'/vendor/lib/modules/')]:
        lines += ['static const char *const '+var+'[] = {', *(f'    "{base}{s}",' for s in files), '    0};']
    (work/'paths.h').write_text('\n'.join(lines)+'\n')
    subprocess.run(['clang','--target=aarch64-linux-gnu','-fuse-ld=lld','-static','-nostdlib',
                    '-ffreestanding','-fno-stack-protector','-Os','-Wall','-Wextra','-Werror',
                    '-I',work,HERE/'guest.c','-o',work/'init'],check=True)
    with (work/'initrd').open('xb') as out:
        def pad(n):
            out.write(bytes(-out.tell()%n))

        def add(name, mode, contents=b'', major=0, minor=0):
            path = name.encode('ascii')+b'\0'
            size = contents.stat().st_size if isinstance(contents,Path) else len(contents)
            fields = (out.tell()+1,mode,0,0,1,0,size,0,0,major,minor,len(path),0)
            out.write(b'070701'+b''.join(b'%08x'%v for v in fields)+path)
            pad(4)
            if isinstance(contents,Path):
                if not contents.is_file():
                    raise ValueError(str(contents))
                with contents.open('rb') as src:
                    shutil.copyfileobj(src,out)
            else:
                out.write(contents)
            pad(4)
        for d in ['dev','proc','sys','lib','lib/modules','vendor','vendor/bin','vendor/lib','vendor_dlkm','tmp']:
            add(d,stat.S_IFDIR|0o755)
        for d,maj,mi in [('console',5,1),('urandom',1,9),('random',1,8),('null',1,3),('kmsg',1,11)]:
            add('dev/'+d,stat.S_IFCHR|0o600,major=maj,minor=mi)
        add('dev/loop0',stat.S_IFBLK|0o400,major=7)
        add('init',stat.S_IFREG|0o755,work/'init')
        if args.vendor_toolbox:
            for d in ['system','system/bin','system/lib64']:
                add(d,stat.S_IFDIR|0o755)
            add('system/bin/linker64',stat.S_IFREG|0o755,Path('/apex/com.android.runtime/bin/linker64'))
            for lib in ['libbase','libc++','liblog','libc','libm','libdl']:
                src='/apex/com.android.runtime/lib64/bionic' if lib in ('libc','libm','libdl') else '/system/lib64'
                # One namespace in this minimal guest: vendor Trim() comes from
                # VNDK31, while the running system's liblog needs newer libc++.
                libdir = args.vendor_toolbox.parent/'vndk31' if lib == 'libbase' else Path(src)
                add('system/lib64/'+lib+'.so',stat.S_IFREG|0o644,libdir/(lib+'.so'))
        if not args.direct:
            add('vendor/bin/modprobe',stat.S_IFREG|0o755,args.vendor_toolbox or args.target/'toolbox_ramdisk')
        add('vendor/lib/modules',stat.S_IFLNK|0o777,b'/vendor_dlkm/lib/modules')
        for f in early:
            add('lib/modules/'+f,stat.S_IFREG|0o644,args.target/'recovery/lib/modules'/f)
        add('candidate.img',stat.S_IFREG|0o400,args.directory/'vendor_dlkm.img')
        add('TRAILER!!!',0)
        pad(512)


def run(work, args):
    machine='virt,gic-version=3'
    command=['qemu-system-aarch64','-machine',machine,'-cpu','max','-accel','tcg',
             '-smp','8' if args.eas_fixture else '2','-m','3072' if args.e31_fixture else '768','-no-reboot','-nodefaults','-nic','none','-display','none',
             '-monitor','none','-serial','stdio','-kernel',args.target/'Image','-dtb',args.dtb,
             '-initrd',work/'initrd','-append','console=ttyAMA0 earlycon=pl011,0x9000000 rdinit=/init '
             'panic=-1 loglevel=5 androidboot.force_normal_boot=1 androidboot.hardware=mt6789 '
             'androidboot.slot_suffix=_a androidboot.dynamic_partitions=true printk.devkmsg=on'+
             (' mem=768M tkv=4294930432 PN=x6833b_h894' if args.e31_fixture else '')+
             (' android_arch_task_struct_size=512 pelt=8' if args.eas_fixture else '')]
    if args.e31_fixture:
        # A sparse high RAM window backs the immutable bootloader address;
        # only synthetic test data is supplied. Linux itself is limited to 768M.
        (work/'tkv.ram').write_bytes(b'fixture=qemu-only\0'.ljust(32768,b'\0'))
        command+=['-device','loader,file='+str(work/'tkv.ram')+',addr=0xffff7000,force-raw=on']
    if args.eas_fixture:
        command+=['-device','loader,file='+str(args.eas_fixture.resolve(strict=True))+',addr=0x6f100000,force-raw=on']
    until=time.monotonic()+args.timeout
    buf=bytearray()
    with selectors.DefaultSelector() as poll, args.log.open('xb') as log, subprocess.Popen(
            command, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT) as guest:
        poll.register(guest.stdout,selectors.EVENT_READ)
        try:
            while time.monotonic()<until and poll.select(max(0,until-time.monotonic())):
                chunk=os.read(guest.stdout.fileno(),65536)
                if not chunk:
                    break
                log.write(chunk)
                log.flush()
                buf.extend(chunk)
                if b'DLKM run stop 0' in buf[-65590:] or len(buf)>12*1024*1024:
                    break
        finally:
            if guest.poll() is None:
                guest.terminate()
                try:
                    guest.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    guest.kill()
    return buf.decode(errors='replace').replace('\r','')


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('directory',type=Path)
    p.add_argument('log',type=Path)
    p.add_argument('--target',type=Path,required=True)
    p.add_argument('--dtb',type=Path,required=True)
    p.add_argument('--vendor-toolbox',type=Path,help='private copy of the phone vendor toolbox, use local Android libraries')
    p.add_argument('--e31-fixture',action='store_true',help='QEMU-only synthetic TKV reservation and boot arguments')
    p.add_argument('--eas-fixture',type=Path,help='QEMU-only synthetic CPU tables from fixture.py --eas')
    p.add_argument('--direct',action='store_true',help='diagnose with finit_module for each DLKM')
    p.add_argument('--development',action='store_true',help='allow an explicitly labeled CI source-build kernel, not the existing phone kernel')
    p.add_argument('--skip',nargs='*',default=[],help='diagnostic omissions for QEMU only; requires --direct')
    p.add_argument('--timeout',type=int,default=210)
    args=p.parse_args()
    if args.skip and not args.direct:
        p.error('skip is only for diagnostic --direct mode')
    if args.eas_fixture and not args.e31_fixture:
        p.error('--eas-fixture requires --e31-fixture')
    report=json.loads((args.directory/'report.json').read_text())
    kernel=report['kernel_sha256']
    ci=args.development and report.get('kind')=='source-ci'
    if (kernel not in (KERNEL,E31_KERNEL) and not ci) or digest(args.target/'Image')!=kernel or digest(args.directory/'vendor_dlkm.img')!=report['image_sha256']:
        p.error('wrong kernel or image')
    early=names(args.target/'recovery/lib/modules/modules.load')
    second=names(args.directory/'tree/lib/modules/modules.load')
    late=names(args.directory/'service.order')
    if len(early)!=report['first_stage'] or set(second+late)!=set(report['modules']) or set(args.skip)-set(second+late):
        p.error('wrong module inventory')
    if 'early_sha256' in report:
        actual={n:digest(args.target/'recovery/lib/modules'/n) for n in early}
        if actual!=report['early_sha256']:
            p.error('changed first-stage module')
    second=[f for f in second if f not in args.skip]
    late=[f for f in late if f not in args.skip]
    with tempfile.TemporaryDirectory(prefix='dlkm-') as temp:
        t=Path(temp)
        initrd(t,args,early,second,late)
        log=run(t,args)
    proc, end, _=log.partition('DLKM proc begin 0')[2].partition('DLKM proc end 0')
    if not end:
        proc=''
    live=set(re.findall(r'^([a-zA-Z0-9_+.-]+) \d+ \d+ \S+ Live ',proc,re.M))
    if not proc:
        print('No final inventory; early finit_module successes:',len(re.findall(r'DLKM finit /lib/modules/\S+ 0',log)),
              'second-stage load acknowledgements:',log.count('Loaded kernel module /vendor_dlkm/'))
    failures={}
    for stage, files in [('early',early),('modules.load',second),('rc',late)]:
        missing=[f for f in files if f[:-3].replace('-','_') not in live]
        failures[stage]=missing if proc else None
        if proc:
            print(f'{stage}: {len(files)-len(missing)}/{len(files)} live; missing: {missing[:18]}')
    findings=re.findall(r'^.*(?:Kernel panic|Unable to handle kernel|Unknown symbol|disagrees about version|'
                        r'Oops:|BUG:|CFI failure|invalid module format|module verification failed|WARNING: CPU:).*$' ,log,re.M|re.I)
    required=['DLKM kernel '+RELEASE+' 0','DLKM mount /vendor_dlkm 0','DLKM proc end 0','DLKM run done 0']
    if not args.direct:
        required+=['DLKM modprobe argc_modules '+str(len(second)), 'DLKM modprobe exit 0']
    absent=[r for r in required if r not in log]
    errors=sorted(set(re.findall(r"Failed to insmod '[^']*/([^/']+)' with args '[^']*': (.*)",log)))
    result={'image':report['image_sha256'],'kernel':kernel,'dtb':digest(args.dtb),'toolbox':None if args.direct else digest(args.vendor_toolbox or args.target/'toolbox_ramdisk'),
            'development':args.development,'target_is_existing_phone_kernel':not ci,
            'e31_fixture':args.e31_fixture,
            'eas_fixture':digest(args.eas_fixture) if args.eas_fixture else None,
            'direct':args.direct,'skipped':args.skip,'live':len(live) if proc else None,'missing':failures,'markers_absent':absent,
            'insmod_errors':errors,'modprobe_exit':re.findall(r'DLKM modprobe exit (-?\d+)',log),
            'link_errors':sorted(set(re.findall(r'^.*CANNOT LINK EXECUTABLE.*$',log,re.M))),
            'findings':findings,'finit_errors':re.findall(r'DLKM finit (\S+) (-\d+)',log),'log':digest(args.log)}
    args.log.with_suffix('.json').write_text(json.dumps(result,indent=2)+'\n')
    if not proc or findings or absent or any(failures.values()) or result['finit_errors'] or errors or result['link_errors']:
        print('Inspect',args.log,'markers absent:',absent,'findings:',findings[:5],
              'insmod:',errors,'link:',result['link_errors'][:1], 'tail:',log[-300:])
        raise SystemExit(1)
    print('QEMU module test completed. MT6789 peripherals and full Android are untested.')


if __name__=='__main__':
    main()
