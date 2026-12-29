#!/system/bin/sh
# Exercise the REAL OrangeFox Mount/ORS parser, not a shell mount substitute.
[ "$(tr -d '\000' </proc/device-tree/model)" = linux,dummy-virt ] || exit 1
[ -c /dev/fox_testfb ] && [ ! -b /dev/block/sdc ] || exit 1
echo 'BOOT-TEST E3 testing standard-path menu'
echo 2 >/proc/sys/kernel/printk
failures=0
mounted=0
failed() {
    echo "BOOT-TEST E3 FAIL $*"
    failures=$((failures+1))
}
n=0
while [ "$n" -lt 60 ] && [ ! -p /system/bin/orsin ]; do sleep 0.3; n=$((n+1)); done
if [ ! -p /system/bin/orsin ]; then
    echo 'BOOT-TEST E3 no ORS'
    tail -20 /tmp/recovery.log
    echo 'BOOT-TEST E3 result=1'
    exit 1
fi
if [ ! -f /tmp/e3-menu-ready ]; then
    echo 'BOOT-TEST E3 missing completed menu stage'
    echo 'BOOT-TEST E3 result=1'
    exit 1
fi
for required in vendor metadata persist tranfs; do
    grep -q " /$required " /etc/fstab || failed "missing-fstab $required"
done
for target in vendor vendor_dlkm odm_dlkm metadata persist tranfs tr_product tr_theme; do
    grep -q " /$target " /etc/fstab || continue
    mounted=$((mounted+1))
    before=$failures
    expected=${target##*/}
    timeout 8 twrp mount /"$target" >/tmp/cmd.out 2>&1 || failed "mount-command $target"
    value=$(/fox-mountns shell -c "cat /$target/TEST.txt")
    [ "$value" = "RAM_$expected" ] || failed "contents $target"
    /fox-mountns shell -c "awk '\$5==\"/$target\" && \$6~/^ro(,|$)/ {ok=1; print \"MINFO \" \$0} END {exit !ok}' /proc/self/mountinfo" || failed "mountinfo $target"
    echo "BOOT-TEST E3 mount /$target value=$value"
    if [ "$target" = persist ]; then
        nested=$(/fox-mountns shell -c 'cat /mnt/vendor/persist/TEST.txt')
        [ "$nested" = RAM_persist ] || failed 'nested-persist-alias'
    fi
    timeout 8 twrp unmount /"$target" >/tmp/cmd.out 2>&1 || failed "unmount-command $target"
    /fox-mountns shell -c "awk '\$5==\"/$target\" {bad=1; print \"RESIDUAL \" \$0} END {exit bad}' /proc/self/mountinfo" || failed "still-mounted $target"
    # GUI mount/unmount must not mask the RAM OEM binaries or drop OEM mounts.
    [ -x /vendor/bin/mcDriverDaemon ] && [ ! -e /vendor/TEST.txt ] || failed "OEM-vendor $target"
    [ "$(cat /metadata/TEST.txt)" = RAM_metadata ] || failed "OEM-metadata $target"
    [ "$(cat /mnt/vendor/persist/TEST.txt)" = RAM_persist ] || failed "OEM-persist $target"
    echo "BOOT-TEST E3 volume /$target errors=$((failures-before))"
done
[ "$mounted" -ge 4 ] || failed 'too-few-volumes'
sha256sum /dev/block/sdc17 /dev/block/sdc18 /dev/block/sdc64 >/tmp/aux-after
cmp -s /tmp/aux-before /tmp/aux-after || failed 'auxiliary-hash-changed'
echo "BOOT-TEST E3 result=$failures"
[ "$failures" = 0 ]
