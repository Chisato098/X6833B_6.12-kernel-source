# SPDX-License-Identifier: GPL-2.0-only
import shutil, subprocess, sys
from pathlib import Path
r=Path(sys.argv[1])
def run(*a):return subprocess.check_output(list(map(str,a)))
def get(f,node,prop):return run('fdtget','-t','x',f,node,prop).decode().strip()
def put(f,node,prop,val):run('fdtput','-t','x',f,node,prop,val)
def apply(f,d):run('fdtoverlay','-i',f,'-o',d,r/'stock-0-0.dtb')
base=r/'base.dtb';stock=r/'trial.dtb';rt='/soc/i2c@11017000/rt-swchg@53';aw='/soc/i2c@1101a000/awinic_haptic@58';legacy='/v908-legacy/legacy-i2c6/awinic_haptic@58';f=r/'test5.dtb';merged=r/'test5-merged.dtb';shutil.copyfile(base,f);apply(base,stock)
# Recheck the charger phandle after applying the stock overlay.
def clone(srcnode,node):
 run('fdtput','-c',f,node)
 for k in run('fdtget','-p',stock,srcnode).decode().split():
  vals=run('fdtget','-t','bx',stock,srcnode,k).decode().split();run('fdtput','-t','bx',f,node,k,*vals)
 for child in run('fdtget','-l',stock,srcnode).decode().split():clone(srcnode+'/'+child,node+'/'+child)
clone(legacy,aw);clone(rt,rt);run('fdtput','-t','s',f,'/soc/i2c@11017000/mt6375@34','status','disabled');ph=get(f,rt,'phandle');print('base RT',ph)
refs=[('/charger','charger'),('/charger','bc12-psy'),('/mtk-ctd','bc12-psy-port0'),('/soc/pwrap@10026000/battery-manager','charger'),('/soc/pwrap@10026000/mt6366/mtk-gauge','charger')]
for n,k in refs:put(f,n,k,ph)
apply(f,merged);print('merged',get(merged,rt,'phandle'),[(k,get(merged,n,k)) for n,k in refs]);print('fw',get(f,aw,'aw8622x_vib_f0_pre'))
# Use V908 bc12, which is updated by fragment 32, and name fallback for battery manager.
for n,k in [refs[1],refs[2],refs[3]]:run('fdtput','-d',f,n,k)
put(f,'/mtk-ctd','bc12',ph);apply(f,merged)
# Keep stock fragments 33/47 off the active single-charger policy.
sink='/v908-legacy/legacy-charger'
run('fdtput','-c',f,sink);put(f,sink,'phandle','210');run('fdtput','-t','s',f,sink,'status','disabled');run('fdtput','-t','s',f,'/__symbols__','charger',sink)
for key in ['usb-charger-current','ac-charger-current','ac-charger-input-current','charging-host-charger-current']:put(f,'/charger',key,hex(500000))
for key in run('fdtget','-p',f,'/charger').decode().split():
 if key.endswith('-cv'):put(f,'/charger',key,hex(min(4200000,int(get(f,'/charger',key),16))))
for key in ['enable-sw-jeita','enable-sw-safety-timer']:run('fdtput',f,'/charger',key)
run('fdtput',f,'/charger','infinix,rt9471-recovery-detect');run('fdtput',f,rt,'infinix,recovery-usb');run('fdtput','-d',f,'/charger','enable-fast-charging-indicator');run('fdtput','-d',f,'/charger','charger');apply(f,merged)
for tree in [f,merged]:
 assert 'infinix,rt9471-recovery-detect' in run('fdtget','-p',tree,'/charger').decode().split();assert get(tree,'/charger','charger-configuration')=='0' and 'charger_configuration' not in run('fdtget','-p',tree,'/charger').decode().split();assert 'infinix,recovery-usb' in run('fdtget','-p',tree,rt).decode();assert run('fdtget',tree,sink,'status').strip()==b'disabled'
 assert int(get(tree,'/charger','battery-cv'),16)==4200000
 for key in ['usb-charger-current','ac-charger-current','ac-charger-input-current','charging-host-charger-current']:assert int(get(tree,'/charger',key),16)==500000

 ref=get(tree,rt,'phandle');assert all(get(tree,n,k)==ref for n,k in [refs[4],('/mtk-ctd','bc12'),(rt+'/rt9471','charger')]);assert get(tree,rt,'interrupts-extended')=='48 4 2' and get(tree,aw,'reset-gpio')=='48 9f 0' and get(tree,aw,'irq-gpio')=='48 e 0';assert run('fdtget',tree,'/soc/i2c@11017000/mt6375@34','status').strip()==b'disabled';assert get(tree,rt+'/rt9471','cv')=='43e6d0';print(tree,ref,'OK')
