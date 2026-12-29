#!/system/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# QEMU-only follow-up to the real OrangeFox/ORS mount test.
set -eu
[ "$(tr -d '\000' </proc/device-tree/model)" = linux,dummy-virt ]
[ ! -b /dev/block/sdc ] && [ ! -e /dev/block/sdc65 ]
sh /e3-mount-report
sha256sum -c /e3-module.sha256 >/tmp/e3-module-check
[ "$(wc -l </tmp/e3-module-check)" -eq 107 ]
echo 'BOOT-TEST E3-Mount hashes=107'
# A normal status request from init/ADB must report the GUI's mount namespace.
sh /cek >/tmp/e3-status
grep -Fx 'namespace=GUI' /tmp/e3-status
grep -Fx 'X6833B OrangeFox E3-Mount' /tmp/e3-status
# No fixture may pretend that the stock ROM or OEM authentication passed.
[ "$(getprop sys.fox.d.accepted)" = 0 ]
[ "$(getprop sys.fox.d.rom)" != matched ]
echo 'BOOT-TEST E3-Mount status=GUI authentication=untested'
