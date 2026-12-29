[ ! -d /proc/device-tree/gpueb-memory-fixture ] || exit 1
failures=0
if insmod /gpueb-memory-test.ko; then
    failures=1
    rmmod gpueb_memory_test
fi
[ ! -d /sys/module/gpueb_memory_test ] || failures=1
echo "GPUEB-MEMORY guard-refused=$((1-failures))"
echo "DRIVERS result=$failures"
