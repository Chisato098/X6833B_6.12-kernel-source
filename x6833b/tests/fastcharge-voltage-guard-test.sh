[ ! -d /proc/device-tree/fastcharge-voltage-fixture ] || exit 1
failures=0
insmod /charger_class.ko || exit 1
if insmod /fastcharge-voltage-test.ko; then
    failures=1
    rmmod fastcharge_voltage_test
fi
[ ! -d /sys/module/fastcharge_voltage_test ] || failures=1
[ ! -e /sys/class/charger/fc-ram-primary ] || failures=1
rmmod charger_class || failures=1
echo "FASTCHARGE-VOLTAGE guard-refused=$((1-failures))"
echo "DRIVERS result=$failures"
