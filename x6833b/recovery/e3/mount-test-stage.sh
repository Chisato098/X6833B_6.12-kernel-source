#!/system/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# QEMU-only positive mount fixture, NEVER the production startup/auth path.
exec >/dev/console 2>&1
set -eux
[ "$(tr -d '\000' </proc/device-tree/model)" = linux,dummy-virt ]
[ -c /dev/fox_testfb ] && [ ! -b /dev/block/sdc ] && [ ! -e /dev/block/sdc65 ]
cmp -s /fox-closed.fstab /odm/etc/fstab.mt6789
for f in 17 18; do blockdev --setro /dev/block/sdc$f; done
sha256sum /dev/block/sdc17 /dev/block/sdc18 /dev/block/sdc64 >/tmp/aux-before
mkfifo -m 600 /system/etc/twrp.fstab
exec 4<>/system/etc/twrp.fstab
cat /system/etc/recovery.fstab >&4
setprop sys.fox.d.stage discover
n=0
while [ "$n" -lt 125 ]; do
    if [ -e /dev/block/by-name/system_ext ]; then break; fi
    n=$((n+1))
    sleep 0.25
done
rm /system/etc/twrp.fstab
pid=$(getprop init.svc_debug_pid.recovery)
[ "$(readlink /proc/1/ns/mnt)" != "$(readlink /proc/$pid/ns/mnt)" ]
echo 'BOOT-TEST E3 private recovery namespace'
mount -t ext4 -o ro,nodev,noexec,nosuid,noatime,noload /dev/block/sdc17 /metadata
mount -t ext4 -o ro,nodev,noexec,nosuid,noatime,noload /dev/block/sdc18 /mnt/vendor/persist
if /fox-menu with-tranfs >/tmp/unsafe-menu; then exit 1; fi
if /fox-mountns publish invalid; then exit 1; fi
# This exact one-shot helper is also used by the phone candidate's fox-stage.
menu=$(timeout 4 /fox-mountns publish with-tranfs)
[ -n "$menu" ] && [ "${#menu}" -le 3072 ]
if /fox-mountns publish with-tranfs; then exit 1; fi
echo 'BOOT-TEST E3 publish ready'
printf '%s\n' "$menu" >/tmp/fixture-menu
sed 's/^/EXTRA /' /tmp/fixture-menu
printf '%s\n' "$menu" >&4
exec 4>&-
echo 'BOOT-TEST E3 menu done'
touch /tmp/e3-menu-ready
