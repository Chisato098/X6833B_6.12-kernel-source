[ "$(tr -d '\000' </proc/device-tree/model)" = linux,dummy-virt ] || exit 1
[ -d /proc/device-tree/fs3001-lifecycle-fixture ] || exit 1
echo 3 >/proc/sys/kernel/printk
failures=0
check() {
    if ! "$@"; then
        echo "FS3001-FF FAIL $*"
        failures=$((failures+1))
    fi
}
for pass in 1 2 3; do
    check insmod /fs3001-lifecycle-test.ko transport=1 ff_tests=1
    params=/sys/module/fs3001_lifecycle_test/parameters
    check test "$(cat "$params/failures")" = 0
    count=$(cat "$params/cases")
    if ! /fs3001-ff-io; then
        echo 'FS3001-FF FAIL evdev client'
        failures=$((failures+1))
        break
    fi
    check test ! -e /proc/tiktap_buf
    check rmmod fs3001_lifecycle_test
    sleep 8.2
    echo "FS3001-FF pass=$pass cases=$count"
done
check insmod /fs3xxx_haptic.ko
check rmmod fs3xxx_haptic
echo "DRIVERS result=$failures"
