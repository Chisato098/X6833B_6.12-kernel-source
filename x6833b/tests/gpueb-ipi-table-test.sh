[ "$(tr -d '\000' </proc/device-tree/model)" = linux,dummy-virt ] || exit 1
[ -d /proc/device-tree/gpueb-ipi-table-fixture ] || exit 1
failures=0
check() {
    if ! "$@"; then
        echo "GPUEB-IPI-TABLE FAIL $*"
        failures=$((failures+1))
    fi
}
for pass in 1 2 3; do
    check insmod /gpueb-ipi-table-test.ko
    params=/sys/module/gpueb_ipi_table_test/parameters
    check test "$(cat "$params/failures")" = 0
    count=$(cat "$params/cases")
    check test "$count" -ge 1000
    check rmmod gpueb_ipi_table_test
    echo "GPUEB-IPI-TABLE pass=$pass cases=$count"
done
echo "DRIVERS result=$failures"
