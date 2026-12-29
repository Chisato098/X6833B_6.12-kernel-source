# Guard before any driver registration or synthetic device write.
[ "$(tr -d '\000' </proc/device-tree/model)" = linux,dummy-virt ] || exit 1
[ -d /proc/device-tree/usb-meta-fixture ] || exit 1
[ ! -d /sys/class/block/sda ] || exit 1
echo 3 >/proc/sys/kernel/printk
mode=$(cat /usb-meta-mode)
failures=0
check() {
    if ! "$@"; then
        echo "META-PORT FAIL $*"
        failures=$((failures+1))
    fi
}
tty_node() {
    name=$1
    tries=0
    until [ -f /sys/class/tty/"$name"/dev ]; do
        tries=$((tries+1))
        [ "$tries" -lt 100 ] || return 1
        sleep 0.05
    done
    number=$(cat /sys/class/tty/"$name"/dev) || return 1
    rm -f /dev/"$name"
    mknod /dev/"$name" c "${number%:*}" "${number#*:}"
}
check insmod /dummy_hcd.ko
check insmod /cdc-acm.ko
for pass in 1 2 3; do
    if [ "$mode" = 0 ]; then live=0; else live=1; fi
    check insmod /usb-meta-test.ko expected="$mode" transport="$live"
    params=/sys/module/usb_meta_test/parameters
    check test "$(cat "$params/failures")" = 0
    count=$(cat "$params/cases")
    if [ "$mode" != 0 ]; then
        check tty_node ttyACM0
        check tty_node ttyGS0
        check /meta-io tty /dev/ttyACM0 /dev/ttyGS0
        if [ "$mode" = 2 ]; then
            check tty_node ttyACM1
            check tty_node ttyGS3
            check /meta-io tty /dev/ttyACM1 /dev/ttyGS3
            check truncate -s 1048576 /tmp/meta-backing.bin
            luns=$(find /sys/devices -path '*/lun0/file')
            check test -n "$luns"
            for lun in $luns; do echo /tmp/meta-backing.bin >"$lun"; done
            number=$(cat /sys/class/block/sda/dev)
            check mknod /dev/block/sda b "${number%:*}" "${number#*:}"
            check /meta-io block /dev/block/sda /tmp/meta-backing.bin
            rm -f /dev/block/sda
        fi
        # Core disconnect/unconfigure/reconfigure must preserve port selection.
        echo 0 >/sys/class/android_usb_meta/android0/enable
        tries=0
        while [ -d /sys/class/tty/ttyACM0 ] && [ "$tries" -lt 100 ]; do
            tries=$((tries+1))
            sleep 0.05
        done
        check test ! -d /sys/class/tty/ttyACM0
        echo 1 >/sys/class/android_usb_meta/android0/enable
        check tty_node ttyACM0
        check tty_node ttyGS0
        check /meta-io tty /dev/ttyACM0 /dev/ttyGS0
    fi
    check rmmod usb_meta_test
    check test ! -d /sys/class/android_usb_meta
    check test ! -d /sys/class/tty/ttyGS0
    check test ! -d /sys/class/tty/ttyACM0
    # Check that the removed monitor never invokes freed module code.
    sleep 3.2
    echo "META-PORT mode=$mode pass=$pass cases=$count"
done
check rmmod cdc_acm
check rmmod dummy_hcd
check insmod /meta.ko
check rmmod meta
echo "DRIVERS result=$failures"
