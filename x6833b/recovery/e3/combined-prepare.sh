#!/system/bin/sh
# QEMU-only preflight. Runs before the synthetic display/storage setup.
exec >/dev/console 2>&1
set -eu
[ "$(tr -d '\000' </proc/device-tree/model)" = linux,dummy-virt ]
[ ! -b /dev/block/sdc ] && [ ! -e /dev/block/sdc17 ]
grep -qx 'QEMU-only combined kernel/modules/mount fixture. NOT a phone image.' /e3-fixture-purpose
[ "$(uname -r)" = "$(cat /e3-kernel.release)" ]
sha256sum -c /e3-stage.sha256 >/tmp/e3-stage-checked
while read -r name; do
    [ ! -e /lib/modules/"$name".ko ]
done </e3-forbidden.load
automatic=0
while read -r name; do
    modprobe -a -d /lib/modules "$name"
    automatic=$((automatic+1))
done </e3-automatic.load
# No optional module may be silently autoloaded. Also reject unexpected drivers.
sed 's/\.ko$//; s/-/_/g' /e3-automatic.load | sort >/tmp/e3-expected-modules
awk '{print $1}' /proc/modules | sort >/tmp/e3-actual-modules
cmp -s /tmp/e3-expected-modules /tmp/e3-actual-modules
for heap in system system-uncached mtk_mm mtk_mm-uncached; do
    [ -e /sys/class/dma_heap/"$heap" ]
done
echo lz4 >/sys/block/zram0/comp_algorithm
echo 12582912 >/sys/block/zram0/disksize
[ "$(cat /sys/block/zram0/disksize)" = 12582912 ]
echo "BOOT-TEST E3 combined preflight automatic=$automatic optional=0 heaps=4 zram=lz4"
touch /tmp/e3-combined-prepared
# Existing setup creates only a RAM display and memfd/loop-backed partitions.
exec /system/bin/sh /prepare-test
