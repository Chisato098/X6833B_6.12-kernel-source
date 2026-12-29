#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Stage a size-limited DLKM for the existing E3.1 pair; never repack its ramdisk."""
import argparse
from collections import Counter
import json
from pathlib import Path
import runpy
import shutil

import assemble as A
from module_abi import check_versions, verify_signatures, SIGNATURE

IMAGE_SHA = '29933aa28f70b02f7f925c7df77f962c02491df83d95137ebc3d2dd93590f089'
BOOT_SHA = '6dd012c5bab2d720396d93278cb63ffef2a9d050fe3e0b297245ba23ba66065b'
VENDOR_BOOT_SHA = 'fb4db04c3e03db220436028581b1dbdfdd1e4632686420d482a6a140371107e7'
STAGE = runpy.run_path(str(A.PORT/'stage-android.py'))
# The matching E3.1 helper owns callback storage. No E2 helper/MDP mix here.
SKIP = {n: why for n, why in A.SKIP.items() if n != 'camera_dip_isp6s'}


def assemble(args):
    target, bundle, stock = args.target, args.bundle, args.stock
    audit = json.loads((target/'inspection.json').read_text())
    A.require((audit['boot_sha256'],audit['vendor_boot_sha256'],audit['kernel_sha256']) ==
              (BOOT_SHA,VENDOR_BOOT_SHA,IMAGE_SHA), 'wrong E3.1 image pair')
    # This immutable config and export map also provide the known built-in list.
    for name in ('kernel.config','vmlinux.symvers'):
        A.require((target/name).read_bytes()==(args.reference/name).read_bytes(),
                  'reference kernel definitions differ: '+name)
    versions = A.check_image(target/'Image',target,IMAGE_SHA)
    early_files = A.module_map(target/'recovery/lib/modules')
    first = [A.key(s) for s in (target/'recovery/lib/modules/modules.load').read_text().splitlines()]
    A.require(len(first)==len(set(first))==182 and len(early_files)==188 and
              set(first)<=early_files.keys(), 'unexpected E3.1 first stage')
    early = {n:early_files[n] for n in first}
    stages = json.loads((bundle/'reports/stages.json').read_text())
    pool = A.module_map(bundle/'extracted/modules') | A.module_map(bundle/'vendor_boot/lib/modules')
    A.require(len(pool)==340, 'not the verified v3b module stage')
    for rel, checksum in stages['sha256'].items():
        if rel.endswith('.ko'):
            name=A.key(Path(rel).name)
            A.require(name in pool and A.digest(pool[name])==checksum, 'changed v3b module: '+name)
    A.require((target/'Image.gz').read_bytes()==(bundle/'kernel/Image.gz').read_bytes() and
              (target/'module-cert.x509').read_bytes()==(bundle/'kernel/module-cert.x509').read_bytes(),
              'kernel or signer not from v3b')
    for n,path in early.items():
        expected=audit['fragments'][1]['selected'].get('lib/modules/'+path.name)
        A.require(expected and A.digest(path)==expected, 'changed E3.1 early module: '+n)
        # E3.1 changed only TKV; never replace it with the pre-fix v3b copy.
        A.require(n=='tkv' or A.digest(path)==A.digest(pool[n]), 'mixed E3.1 module: '+n)
    pool.update(early_files)
    old = A.module_map(stock/'lib/modules')
    load5 = (stock/'lib/modules/modules.load').read_text().splitlines()
    running=set((stock/'running.modules').read_text().splitlines())
    A.require(len(old)==202 and len(load5)==178 and load5==A.R['read_list']('vendor_dlkm.load'),
              'unexpected stock partition inventory')
    builtins={A.key(Path(s).name) for s in (args.reference/'modules.builtin').read_text().splitlines()}
    late=[A.key(n) for n in stages['insmod']]
    A.require(set(late)==set(A.LATE), 'changed service module inventory')
    mapping,roots={},[]
    for filename in load5:
        name=A.key(filename)
        dest=A.key(A.REF['REPLACEMENTS'].get(Path(filename).stem,Path(filename).stem))
        if dest in early:
            mapping[name]=('vendor_boot',early[dest].name)
        elif name in SKIP:
            mapping[name]=('excluded',SKIP[name])
        elif dest in builtins and dest not in pool:
            mapping[name]=('built-in',dest)
        elif dest in pool:
            A.require(dest not in STAGE['HOLD'], 'unvalidated held root: '+dest)
            roots.append(dest)
            mapping[name]=('modules.load',pool[dest].name)
        else:
            mapping[name]=('unported','no verified v3b candidate')
    selected,deps={},{}

    def discover(n):
        if n in selected:
            return
        A.require(n in pool, 'unavailable provider: '+n)
        A.require(n not in STAGE['HOLD'] and n not in ('device_apc_common_legacy',),
                  'held or conflicting provider: '+n)
        mod=selected[n]=A.module(pool[n])
        deps[n]=list(mod.depends)
        for kind,dep in STAGE['soft_edges'](mod):
            if kind=='pre:':
                deps[n].append(dep)
            else:
                A.require(n in early and dep in early, 'post softdep requires review: '+n)
        for dep in deps[n]:
            discover(dep)

    # Board functions already present in the E3.1 ramdisk are not duplicated.
    # RT9471 is intentionally held by the matching BSP and must not be silently
    # introduced with the stock dual-divider charging policy.
    board=[A.key(n) for n in A.BOARD if n!='rt9471']
    preferred=board+[A.key(n) for n in A.START]+roots
    for n in first+preferred+late:
        discover(n)
    A.require(A.order(first,deps)==first, 'the original early order is incomplete')
    load=A.order(preferred,deps,early)
    A.require(not set(load)&set(late), 'service driver in automatic list')
    A.require(A.order(late,deps,first+load)==late, 'missing service provider')
    STAGE['validate_rc'](selected,late,first+load)
    ordered=[selected[n] for n in first+load+late]
    count,errors=check_versions(ordered,versions)
    A.require(not errors,'ABI errors:\n'+'\n'.join(errors[:30]))
    args.out.mkdir(parents=True,exist_ok=False)
    tree=args.out/'tree'
    modules=tree/'lib/modules'
    modules.mkdir(parents=True)
    (tree/'etc').mkdir()
    for n in ('NOTICE.xml.gz','build.prop','fs_config_dirs','fs_config_files'):
        shutil.copyfile(stock/'etc'/n,tree/'etc'/n)
    report={'purpose':'Experimental E3.1 second-stage candidate; Android/hardware not verified.',
            'release':A.RELEASE,'kernel_sha256':IMAGE_SHA,'boot_sha256':BOOT_SHA,
            'vendor_boot_sha256':VENDOR_BOOT_SHA,'kernel_exports':len(versions),
            'stock_sha256':A.digest(stock/'vendor_dlkm_a.img'),'stock_modules':202,
            'first_stage':len(first),'early_optional':sorted(set(early_files)-set(first)),
            'early_sha256':{early[n].name:A.digest(early[n]) for n in first},
            'load':len(load),'service_insmod':len(late),'crc_checks':count,'modules':{},
            'limitations':['Recovery-derived early charging policy is unchanged and unvalidated.',
                          'RT9471/SC8548 and fast-charge algorithms are not added.',
                          'Clock-disable/debug modules already in E3.1 cannot be removed by DLKM.',
                          'No boot, vendor_boot, DTBO, vbmeta or partition resizing is performed.']}
    for n in load+late:
        mod=selected[n]
        dest=modules/mod.path.name
        signed=A.compact(mod.path,dest,True)
        A.require(A.info(mod.path)==A.info(dest), 'metadata changed: '+n)
        if signed:
            verify_signatures([dest],(target/'module-cert.x509').read_bytes())
        report['modules'][dest.name]={'bytes':dest.stat().st_size,'sha256':A.digest(dest),
                                     'source_sha256':A.digest(mod.path),'origin':'verified-v3b',
                                     'dependencies':list(mod.depends),'firmware':list(mod.firmware),
                                     'early_deps':[d for d in deps[n] if d in early]}
        selected[n]=A.module(dest)
    A.R['check_board_bindings']([selected[n] for n in first+load+late])
    stripped_count,errors=check_versions([selected[n] for n in first+load+late],versions)
    A.require(not errors and stripped_count==count, 'ABI changed during compacting: '+str(errors[:5]))
    # Use the current upstream Android metadata writer. First-stage paths are
    # recorded in the report, not left pointing at the retired /lib/modules.
    files,external,ignored=STAGE['metadata'](selected,load+late,load,A.BASE.rstrip('/'),first)
    for name,lines in files.items():
        A.write_lines(modules/name,lines)
    report.update(early_dependencies=external,unrepresentable_aliases=ignored)
    A.write_lines(args.out/'service.order',[selected[n].path.name for n in late])
    rows=['stock\tactive\tstock_release\tstruct_module\tstatus\t6.12_or_reason']
    counts=Counter()
    for n,path in old.items():
        md=A.info(path)
        status,why=mapping.get(n,('service',pool[n].name) if n in late else ('inactive','-'))
        counts[status]+=1
        rows.append('\t'.join([path.name,str(int(n in running)),md['vermagic'][0].split()[0],
                               str(md['module_bytes']),status,why]))
    A.write_lines(args.out/'stock.tsv',rows)
    report['stock_accounting']=dict(counts)
    report['file_blocks']=sum((p.stat().st_size+4095)//4096 for p in tree.rglob('*') if p.is_file())
    (args.out/'report.json').write_text(json.dumps(report,indent=2)+'\n')
    print(f'E3.1: {len(first)} early + {len(load)} DLKM + {len(late)} RC; {count} CRCs; '
          f'{report["file_blocks"]} data blocks / 9074 total; stock: {dict(counts)}')


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('out',type=Path)
    for name in ('target','bundle','stock','reference'):
        p.add_argument('--'+name,type=Path,required=True)
    assemble(p.parse_args())
