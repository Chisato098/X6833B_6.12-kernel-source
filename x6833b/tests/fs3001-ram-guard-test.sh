[ ! -d /proc/device-tree/fs3001-ram-fixture ] || exit 1
failures=0
if insmod /fs3001-ram-test.ko; then
    failures=1
    rmmod fs3001_ram_test
fi
[ ! -d /sys/module/fs3001_ram_test ] || failures=1
echo "FS3001-RAM guard-refused=$((1-failures))"
echo "DRIVERS result=$failures"
