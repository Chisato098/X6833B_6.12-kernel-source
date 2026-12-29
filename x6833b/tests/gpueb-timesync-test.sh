[ "$(tr -d '\000' </proc/device-tree/model)" = linux,dummy-virt ] || exit 1
[ -d /proc/device-tree/gpueb-timesync-fixture ] || exit 1
failures=0
check() {
    if ! "$@"; then
        echo "GPUEB-TIMESYNC FAIL $*"
        failures=$((failures+1))
    fi
}
check insmod /mtk-mbox.ko
for pass in 1 2 3; do
    check insmod /gpueb-timesync-test.ko
    params=/sys/module/gpueb_timesync_test/parameters
    check test "$(cat "$params/failures")" = 0
    count=$(cat "$params/cases")
    check test "$count" -ge 80
    check rmmod gpueb_timesync_test
    echo "GPUEB-TIMESYNC pass=$pass cases=$count"
done
check rmmod mtk_mbox
echo "DRIVERS result=$failures"
