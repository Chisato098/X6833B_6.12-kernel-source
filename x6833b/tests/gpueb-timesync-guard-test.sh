[ ! -d /proc/device-tree/gpueb-timesync-fixture ] || exit 1
failures=0
insmod /mtk-mbox.ko || exit 1
if insmod /gpueb-timesync-test.ko; then
    failures=1
    rmmod gpueb_timesync_test
fi
[ ! -d /sys/module/gpueb_timesync_test ] || failures=1
rmmod mtk_mbox || failures=1
echo "GPUEB-TIMESYNC guard-refused=$((1-failures))"
echo "DRIVERS result=$failures"
