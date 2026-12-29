[ ! -d /proc/device-tree/fs3001-lifecycle-fixture ] || exit 1
failures=0
if insmod /fs3001-lifecycle-test.ko; then
    echo 'FS3001-LIFE FAIL accepted an unmarked tree'
    failures=1
    rmmod fs3001_lifecycle_test
fi
[ ! -d /sys/module/fs3001_lifecycle_test ] || failures=1
echo "FS3001-LIFE guard-refused=$((1-failures))"
echo "DRIVERS result=$failures"
