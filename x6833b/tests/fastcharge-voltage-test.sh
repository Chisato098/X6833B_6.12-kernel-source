[ "$(tr -d '\000' </proc/device-tree/model)" = linux,dummy-virt ] || exit 1
[ -d /proc/device-tree/fastcharge-voltage-fixture ] || exit 1
failures=0
check() {
    if ! "$@"; then
        echo "FASTCHARGE-VOLTAGE FAIL $*"
        failures=$((failures+1))
    fi
}
check insmod /charger_class.ko
for pass in 1 2 3; do
    check insmod /fastcharge-voltage-test.ko
    params=/sys/module/fastcharge_voltage_test/parameters
    check test "$(cat "$params/failures")" = 0
    count=$(cat "$params/cases")
    check test "$count" -ge 500
    check rmmod fastcharge_voltage_test
    echo "FASTCHARGE-VOLTAGE pass=$pass cases=$count"
done
check insmod /tran_fastcharge_voltage.ko
check rmmod tran_fastcharge_voltage
# Unload also checks that no fixture module reference was leaked into the class.
check rmmod charger_class
echo "DRIVERS result=$failures"
