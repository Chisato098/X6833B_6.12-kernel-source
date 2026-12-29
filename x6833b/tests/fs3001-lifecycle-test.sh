[ "$(tr -d '\000' </proc/device-tree/model)" = linux,dummy-virt ] || exit 1
[ -d /proc/device-tree/fs3001-lifecycle-fixture ] || exit 1
echo 3 >/proc/sys/kernel/printk
failures=0
check() {
    if ! "$@"; then
        echo "FS3001-LIFE FAIL $*"
        failures=$((failures+1))
    fi
}
for pass in 1 2 3; do
    check insmod /fs3001-lifecycle-test.ko
    params=/sys/module/fs3001_lifecycle_test/parameters
    check test "$(cat "$params/failures")" = 0
    count=$(cat "$params/cases")
    check test "$count" -ge 120
    check test ! -d /sys/class/leds/foursemi_vibrator
    check rmmod fs3001_lifecycle_test
    # Cross both the timer deadlines and the original firmware-work deadline.
    sleep 8.2
    echo "FS3001-LIFE pass=$pass cases=$count"
done
check insmod /fs3xxx_haptic.ko
check rmmod fs3xxx_haptic
echo "DRIVERS result=$failures"
