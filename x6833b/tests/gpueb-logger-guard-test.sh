[ "$(tr -d '\000' </proc/device-tree/model)" = linux,dummy-virt ] || exit 1
if insmod /gpueb-logger-test.ko; then
    echo 'GPUEB-LOGGER FAIL unmarked DT accepted'
    rmmod gpueb_logger_test
    echo 'DRIVERS result=1'
else
    if [ -e /sys/class/misc/gpueb ] || grep -q '^gpueb_logger_test ' /proc/modules; then
        echo 'GPUEB-LOGGER FAIL publication without marker'
        echo 'DRIVERS result=1'
    else
        echo 'GPUEB-LOGGER guard-refused=1'
        echo 'DRIVERS result=0'
    fi
fi
