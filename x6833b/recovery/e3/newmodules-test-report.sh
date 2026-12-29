#!/system/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# QEMU-only. Use the actual new-module candidate, not the E1/E2 module set.
set -eu
[ "$(tr -d '\000' </proc/device-tree/model)" = linux,dummy-virt ]
[ ! -b /dev/block/sdc ] && [ ! -e /dev/block/sdc65 ]
sh /e3-combined-report
sh /cek >/tmp/e3-newmodules-status
grep -Fx 'namespace=GUI' /tmp/e3-newmodules-status
grep -Fx 'X6833B OrangeFox E3-NewModules' /tmp/e3-newmodules-status
[ "$(getprop sys.fox.d.accepted)" = 0 ]
[ "$(getprop sys.fox.d.rom)" != matched ]
echo 'BOOT-TEST E3-NewModules status=GUI authentication=untested'
