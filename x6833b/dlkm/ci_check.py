#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Check exact QEMU limitations without calling failed loads successful."""
import argparse
import json
from pathlib import Path

EXPECTED={'mtk-lpm-plat-v1-legacy.ko','mtk-lpm-dbg-mt6789-legacy.ko'}


def check(report):
    errors=[]
    if not report.get('development') or report.get('target_is_existing_phone_kernel') is not False:
        errors.append('source CI and existing phone images must be distinguished')
    if report.get('missing')!={'early':[],'modules.load':sorted(EXPECTED),'rc':[]}:
        # Inventory order is the real load order, not alphabetical.
        m=report.get('missing',{})
        if m.get('early')!=[] or m.get('rc')!=[] or set(m.get('modules.load') or [])!=EXPECTED:
            errors.append('unexpected missing inventory')
    if report.get('live')!=316:
        errors.append('expected 182 early + 126 late + 8 services live')
    if report.get('findings') or report.get('markers_absent') or report.get('link_errors') or report.get('skipped'):
        errors.append('kernel failure, incomplete run, link error or diagnostic skip')
    if not report.get('direct'):
        errors.append('source-only CI must not bundle the proprietary vendor toolbox')
    actual={Path(name).name:int(code) for name,code in report.get('finit_errors',[])}
    if set(actual)!=EXPECTED or any(v!=-19 for v in actual.values()):
        errors.append('unexpected finit_module failures')
    if errors:
        raise ValueError('; '.join(errors))
    return {'ci_contract_passed':True,'all_modules_loaded':False,'physical_android_boot_tested':False,
            'early':'182/182','late':'126/128','service':'8/8','missing':sorted(EXPECTED),
            'explanation':'No physical SPM/MCUSYS resources are emulated; -ENODEV is retained, not counted as success.'}


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('report',type=Path)
    p.add_argument('output',type=Path)
    a=p.parse_args()
    result=check(json.loads(a.report.read_text()))
    a.output.write_text(json.dumps(result,indent=2)+'\n')
    print(json.dumps(result,indent=2))
