#!/system/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# QEMU-only negative test. The REAL candidate fox-stage must fail closed.
exec >/dev/console 2>&1
set -eux
[ "$(tr -d '\000' </proc/device-tree/model)" = linux,dummy-virt ]
[ -c /dev/fox_testfb ] && [ ! -b /dev/block/sdc ] && [ ! -e /dev/block/sdc65 ]
n=0
while [ "$n" -lt 200 ]; do
    if [ "$(getprop init.svc.fox-stage)" = stopped ] &&
       grep -q 'Partition Logs:' /tmp/recovery.log 2>/dev/null; then break; fi
    n=$((n+1))
    sleep 0.5
done
reason=$(getprop sys.fox.d.reason)
echo "BOOT-TEST E3-NewModules startup observed stage=$(getprop sys.fox.d.stage) reason=$reason GUI=$(getprop init.svc.recovery)"
[ "$(getprop init.svc.fox-stage)" = stopped ]
# TCG may time out at the original reader deadline. Neither that nor a missing
# physical board/watchdog/TEE is permission to accept a ROM or publish /data.
case "$reason" in reader|board|version|watchdog|transport|ufs) ;; *) exit 1 ;; esac
[ "$(getprop sys.fox.d.accepted)" = 0 ]
[ "$(getprop sys.fox.d.rom)" != matched ]
[ "$(getprop init.svc.recovery)" = running ]
pid=$(getprop init.svc_debug_pid.recovery)
[ "$(readlink /proc/$pid/exe)" = /system/bin/recovery ]
[ "$(readlink /proc/1/ns/mnt)" != "$(readlink /proc/$pid/ns/mnt)" ]
cmp -s /fox-closed.fstab /odm/etc/fstab.mt6789
[ ! -e /system/etc/twrp.fstab ]
# The real OrangeFox parser copies the still-closed ODM fstab AFTER FIFO EOF
# (partitionmanager.cpp Process_Fstab). Its existence is normal; accepting an
# opened /data fstab is not. Check bytes rather than incorrectly requiring no file.
if [ -e /system/etc/additional.fstab ]; then
    cmp -s /fox-closed.fstab /system/etc/additional.fstab
fi
[ ! -e /dev/block/fox-d-view ]
for service in mobicore vendor.keymint-trustonic vendor.gatekeeper-1-0 keystore2; do
    [ "$(getprop init.svc.$service)" != running ]
done
sh /cek >/tmp/e3-startup-status
grep -Fx 'namespace=GUI' /tmp/e3-startup-status
grep -Fx "stop=$reason" /tmp/e3-startup-status
[ "$(uname -r)" = "$(cat /e3-kernel.release)" ]
sha256sum -c /e3-stage.sha256 >/tmp/e3-startup-hashes
[ "$(wc -l </e3-automatic.load)" -eq 182 ]
[ "$(wc -l </e3-optional.load)" -eq 6 ]
echo "BOOT-TEST E3-NewModules startup=fail-closed reason=$reason accepted=0 GUI=running modules=188"
echo 'BOOT-TEST E3-NewModules startup result=0'
echo 'X6833B-QEMU done'
