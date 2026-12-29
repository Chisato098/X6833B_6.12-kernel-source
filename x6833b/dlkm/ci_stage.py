#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Create a QEMU-only E3-shaped load test from one fresh public-source BSP."""
import argparse
import gzip
import json
from pathlib import Path
import runpy
import shutil
import subprocess

import assemble as A
from module_abi import check_versions, read_symvers, verify_signatures, SIGNATURE

HERE=Path(__file__).resolve().parent
STAGE=runpy.run_path(str(A.PORT/'stage-android.py'))
MAKE=runpy.run_path(str(A.PORT/'make-dlkm.py'))


def profile(name):
    rows=(HERE/'profiles'/name).read_text().splitlines()
    A.require(rows and len(rows)==len(set(rows)) and
              all(A.R['MODULE_NAME'].fullmatch(s[:-3]) and s.endswith('.ko') for s in rows),
              'invalid CI name-only profile')
    return rows


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('bundle',type=Path)
    p.add_argument('output',type=Path)
    p.add_argument('--tools',type=Path,required=True)
    args=p.parse_args()
    A.require(not args.output.exists(), 'new CI directory required')
    names=[profile(n) for n in ('e31-early.load','e31-dlkm.load','e31-service.order')]
    A.require(list(map(len,names))==[182,128,8] and len(set(sum(names,[])))==318,
              'unexpected CI inventory')
    source=A.module_map(args.bundle/'modules')
    mods={A.key(n):A.module(source[A.key(n)]) for n in sum(names,[])}
    groups=[[A.key(s) for s in group] for group in names]
    first,second,rc=groups
    A.require(A.order(first,{n:m.depends for n,m in mods.items()})==first,
              'early dependency profile no longer valid')
    A.require(A.order(second,{n:m.depends for n,m in mods.items()},first)==second,
              'late dependency profile no longer valid')
    STAGE['validate_rc'](mods,rc,first+second)
    release=(args.bundle/'kernel.release').read_text().strip()
    A.require(release==A.RELEASE,'unexpected source-build release')
    A.R['check_image'](args.bundle/'Image.gz',release,(args.bundle/'module-cert.x509').read_bytes())
    A.R['check_boot_config']((args.bundle/'kernel.config').read_text().splitlines())
    versions=read_symvers(args.bundle/'vmlinux.symvers')
    count,errors=check_versions([mods[n] for n in first+second+rc],versions)
    A.require(not errors,'CI ABI errors: '+str(errors[:10]))
    target=args.output/'target'
    early=target/'recovery/lib/modules'
    late=args.output/'tree/lib/modules'
    early.mkdir(parents=True)
    late.mkdir(parents=True)
    for filename in ('Image.gz','module-cert.x509','kernel.config','vmlinux.symvers','kernel.release'):
        shutil.copyfile(args.bundle/filename,target/filename)
    (target/'Image').write_bytes(gzip.decompress((target/'Image.gz').read_bytes()))
    for n in first+second+rc:
        old=mods[n]
        dest=(early if n in first else late)/old.path.name
        A.compact(old.path,dest,True)
        A.require(A.info(old.path)==A.info(dest),'stripping changed CI metadata')
        mods[n]=A.module(dest)
    A.write_lines(early/'modules.load',names[0])
    text,external,ignored=STAGE['metadata'](mods,second+rc,second,A.BASE.rstrip('/'),first)
    for filename,rows in text.items():
        A.write_lines(late/filename,rows)
    A.write_lines(args.output/'service.order',names[2])
    checked,errors=check_versions([mods[n] for n in first+second+rc],versions)
    A.require(not errors and count==checked,'stripped CI ABI errors: '+str(errors[:10]))
    verify_signatures([m.path for m in mods.values() if m.path.read_bytes().endswith(SIGNATURE)],
                      (target/'module-cert.x509').read_bytes())
    # Reuse the independently checked generic ext4 builder. This image has no
    # stock ROM metadata, phone AVB/footer or proprietary input material.
    stage=args.output/'stage'
    stage.mkdir()
    shutil.copytree(args.output/'tree',stage/'vendor_dlkm')
    metadata={'vendor_dlkm':names[1],'insmod':names[2],'optional':[],
              'sha256':{'vendor_dlkm/lib/modules/'+f.name:A.digest(f) for f in late.iterdir()}}
    (stage/'stages.json').write_text(json.dumps(metadata,indent=2)+'\n')
    image=args.output/'vendor_dlkm.img'
    MAKE['build'](stage.resolve(),image.resolve(),args.tools.resolve(),37167104)
    report={'kind':'source-ci','purpose':'Fresh public-source BSP integration only; not validation or replacement of existing E3.1 phone images.',
            'release':release,'kernel_sha256':A.digest(target/'Image'),'first_stage':182,'load':128,
            'service_insmod':8,'image_sha256':A.digest(image),'crc_checks':count,
            'early_sha256':{mods[n].path.name:A.digest(mods[n].path) for n in first},
            'modules':{mods[n].path.name:{'sha256':A.digest(mods[n].path),'dependencies':list(mods[n].depends)} for n in second+rc},
            'early_dependencies':external,'unrepresentable_aliases':ignored}
    (args.output/'report.json').write_text(json.dumps(report,indent=2)+'\n')
    print(f'Public-source CI only: 182 early + 128 late + 8 RC, {count} matching symbol versions')


if __name__=='__main__':
    main()
