# Refusal test only: do not load the dummy USB provider or a physical driver.
[ ! -d /proc/device-tree/usb-meta-fixture ] || exit 1
failures=0
if insmod /usb-meta-test.ko expected=0; then
    echo 'USB-META FAIL fixture accepted an unmarked device tree'
    failures=1
    rmmod usb_meta_test
fi
[ ! -d /sys/module/usb_meta_test ] || failures=1
[ ! -d /sys/class/android_usb_meta ] || failures=1
echo "USB-META guard-refused=$((1-failures))"
echo "DRIVERS result=$failures"
