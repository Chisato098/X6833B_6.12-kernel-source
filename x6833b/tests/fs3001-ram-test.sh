[ "$(tr -d '\000' </proc/device-tree/model)" = linux,dummy-virt ] || exit 1
[ -d /proc/device-tree/fs3001-ram-fixture ] || exit 1
echo 3 >/proc/sys/kernel/printk
failures=0
check() {
    if ! "$@"; then
        echo "FS3001-RAM FAIL $*"
        failures=$((failures+1))
    fi
}
for pass in 1 2 3; do
    check insmod /fs3001-ram-test.ko
    params=/sys/module/fs3001_ram_test/parameters
    check test "$(cat "$params/failures")" = 0
    count=$(cat "$params/cases")
    check test "$count" -ge 1500
    check rmmod fs3001_ram_test
    echo "FS3001-RAM pass=$pass cases=$count"
done
# No device with the driver's actual fshaptic ID exists in this guest.
check insmod /fs3xxx_haptic.ko
check rmmod fs3xxx_haptic
echo "DRIVERS result=$failures"
