# QEMU-only lifecycle tests. No disks, physical USB, firmware or OEM services.
[ "$(tr -d '\000' </proc/device-tree/model)" = linux,dummy-virt ] || exit 1
[ -d /proc/device-tree/usb-meta-fixture ] || exit 1
[ ! -b /dev/block/sda ] && [ ! -b /dev/block/sdc ] || exit 1
echo 3 >/proc/sys/kernel/printk
mode=$(cat /usb-meta-mode)
failures=0
check() {
    if ! "$@"; then
        echo "USB-META FAIL $*"
        failures=$((failures+1))
    fi
}
params=/sys/module/usb_meta_test/parameters
check insmod /dummy_hcd.ko
for pass in 1 2 3; do
    check insmod /usb-meta-test.ko expected="$mode"
    check test -d "$params"
    check test "$(cat "$params/failures")" = 0
    count=$(cat "$params/cases")
    check test "$count" -ge 100
    check rmmod usb_meta_test
    check test ! -d /sys/class/android_usb_meta
    # Cross the original 3-second monitor deadline after the code is unloaded.
    sleep 3.2
    echo "USB-META mode=$mode pass=$pass cases=$count"
done
check rmmod dummy_hcd
# Also load/unload the standalone candidate, with no matching device nodes.
check insmod /usb_meta.ko
check rmmod usb_meta
echo "DRIVERS result=$failures"
