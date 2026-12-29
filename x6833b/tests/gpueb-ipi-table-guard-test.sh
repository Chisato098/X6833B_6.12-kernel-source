[ ! -d /proc/device-tree/gpueb-ipi-table-fixture ] || exit 1
failures=0
if insmod /gpueb-ipi-table-test.ko; then
    failures=1
    rmmod gpueb_ipi_table_test
fi
[ ! -d /sys/module/gpueb_ipi_table_test ] || failures=1
echo "GPUEB-IPI-TABLE guard-refused=$((1-failures))"
echo "DRIVERS result=$failures"
