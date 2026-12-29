[ "$(tr -d '\000' </proc/device-tree/model)" = linux,dummy-virt ] || exit 1
[ -d /proc/device-tree/fs3001-lifecycle-fixture ] || exit 1
echo 3 >/proc/sys/kernel/printk
failures=0
check() {
    if ! "$@"; then
        echo "FS3001-STREAM FAIL $*"
        failures=$((failures+1))
    fi
}
run_passes() {
for pass in 1 2 3; do
    check insmod /fs3001-lifecycle-test.ko transport=1
    params=/sys/module/fs3001_lifecycle_test/parameters
    check test "$(cat "$params/failures")" = 0
    count=$(cat "$params/cases")
    if ! /fs3001-stream-io; then
        cat /proc/tiktap_buf
        cat /sys/module/fs3001_lifecycle_test/refcnt
        failures=$((failures+1))
        return 1
    fi
    check test "$(cat "$params/detach")" = Y
    check test ! -e /proc/tiktap_buf
    check rmmod fs3001_lifecycle_test
    sleep 8.2
    echo "FS3001-STREAM pass=$pass cases=$count"
done
}
run_passes
check insmod /fs3xxx_haptic.ko
check rmmod fs3xxx_haptic
echo "DRIVERS result=$failures"
