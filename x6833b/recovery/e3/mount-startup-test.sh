#!/system/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Diskless QEMU negative test: run the candidate's REAL fox-stage, not a stub.
exec >/dev/console 2>&1
set -eu
[ "$(tr -d '\000' </proc/device-tree/model)" = linux,dummy-virt ]
[ -c /dev/fox_testfb ] && [ ! -b /dev/block/sdc ] && [ ! -e /dev/block/sdc65 ]
n=0
while [ "$n" -lt 120 ]; do
    if [ "$(getprop init.svc.fox-stage)" = stopped ] &&
       grep -q 'Partition Logs:' /tmp/recovery.log 2>/dev/null; then break; fi
    n=$((n+1))
    sleep 0.5
done
[ "$(getprop init.svc.fox-stage)" = stopped ]
[ "$(getprop sys.fox.d.reason)" = board ]
[ "$(getprop sys.fox.d.accepted)" = 0 ]
[ "$(getprop sys.fox.d.rom)" != matched ]
[ "$(getprop init.svc.recovery)" = running ]
pid=$(getprop init.svc_debug_pid.recovery)
[ "$(readlink /proc/$pid/exe)" = /system/bin/recovery ]
[ "$(readlink /proc/1/ns/mnt)" != "$(readlink /proc/$pid/ns/mnt)" ]
cmp -s /fox-closed.fstab /odm/etc/fstab.mt6789
[ ! -e /system/etc/twrp.fstab ] && [ ! -e /system/etc/additional.fstab ]
[ ! -e /dev/block/fox-d-view ]
for service in mobicore vendor.keymint-trustonic vendor.gatekeeper-1-0 keystore2; do
    [ "$(getprop init.svc.$service)" != running ]
done
sh /cek >/tmp/startup-status
grep -Fx 'namespace=GUI' /tmp/startup-status
grep -Fx 'stop=board' /tmp/startup-status
sha256sum -c /e3-module.sha256 >/tmp/e3-module-check
[ "$(wc -l </tmp/e3-module-check)" -eq 107 ]
echo 'BOOT-TEST E3-Mount startup=fail-closed reason=board accepted=0 GUI=running hashes=107'
echo 'BOOT-TEST E3-Mount startup result=0'
echo 'X6833B-QEMU done'
