[ "$(tr -d '\000' </proc/device-tree/model)" = linux,dummy-virt ] || exit 1
[ -d /proc/device-tree/gpueb-logger-fixture ] || exit 1
echo 3 >/proc/sys/kernel/printk
failures=0
check() {
    if ! "$@"; then
        echo "GPUEB-LOGGER FAIL $*"
        failures=$((failures+1))
    fi
}
for pass in 1 2 3; do
    check insmod /gpueb-logger-test.ko
    if ! /gpueb-logger-io; then
        echo 'GPUEB-LOGGER FAIL VFS client'
        failures=$((failures+1))
        break
    fi
    check test "$(cat /sys/module/gpueb_logger_test/parameters/failures)" = 0
    count=$(cat /sys/module/gpueb_logger_test/parameters/cases)
    check rmmod gpueb_logger_test
    sleep 0.1
    echo "GPUEB-LOGGER pass=$pass cases=$count"
done
echo "DRIVERS result=$failures"
