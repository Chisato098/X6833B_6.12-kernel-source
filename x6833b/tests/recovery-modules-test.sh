# Disposable RAM-only guest. Test the exact staged /lib/modules metadata.
echo 3 >/proc/sys/kernel/printk
failures=0
automatic=0
optional=0
for forbidden in mtk_chg_det shrink_slabd mtk-scp-audio clk-bringup iommu_test; do
    [ ! -e /lib/modules/"$forbidden".ko ] || failures=$((failures+1))
done
while read -r name; do
    if modprobe -a -d /lib/modules "$name" >/tmp/mod-result 2>&1; then
        automatic=$((automatic+1))
    else
        echo "FAIL automatic $name"
        cat /tmp/mod-result
        failures=$((failures+1))
    fi
done </lib/modules/modules.load.recovery
echo "RECOVERY automatic=$automatic loaded=$(wc -l </proc/modules)"
while read -r name; do
    if modprobe -a -d /lib/modules "$name" >/tmp/mod-result 2>&1; then
        optional=$((optional+1))
    else
        echo "FAIL optional $name"
        cat /tmp/mod-result
        failures=$((failures+1))
    fi
done </recovery-optional.load
[ "$automatic" = "$(wc -l </lib/modules/modules.load.recovery)" ] || failures=$((failures+1))
[ "$optional" = "$(wc -l </recovery-optional.load)" ] || failures=$((failures+1))
for heap in system system-uncached mtk_mm mtk_mm-uncached; do
    [ -e /sys/class/dma_heap/"$heap" ] || failures=$((failures+1))
done
echo lz4 >/sys/block/zram0/comp_algorithm || failures=$((failures+1))
echo 12582912 >/sys/block/zram0/disksize || failures=$((failures+1))
[ "$(cat /sys/block/zram0/disksize)" = 12582912 ] || failures=$((failures+1))
echo "RECOVERY optional=$optional loaded=$(wc -l </proc/modules)"
echo "DRIVERS result=$failures"
