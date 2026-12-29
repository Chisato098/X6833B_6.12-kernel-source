# Only a disposable QEMU RAM guest with the synthetic I2C/GPIO DT fixture.
[ "$(tr -d '\000' </proc/device-tree/model)" = linux,dummy-virt ] || exit 1
[ -d /proc/device-tree/haptic-test-valid ] && [ ! -b /dev/block/sdc ] || exit 1
echo 3 >/proc/sys/kernel/printk
failures=0
cases=0
check() {
    cases=$((cases+1))
    if ! "$@"; then
        echo "HAPTIC FAIL pass=$pass case=$cases $*"
        failures=$((failures+1))
    fi
}
select_case() {
    echo "$1" >"$params/scenario"
}
bound() {
    [ "$(cat "$params/bound")" = "$1" ]
}
ram_num() {
    grep -qx "ram_num = $1" "$led/ram_num"
}
wait_ram() {
    n=0
    while [ "$n" -lt 80 ]; do
        ram_num "$1" && return 0
        sleep 0.05
        n=$((n+1))
    done
    return 1
}
wait_fault() {
    n=0
    while [ "$n" -lt 80 ]; do
        [ "$(cat "$params/ram_faults")" -gt "$1" ] && return 0
        sleep 0.05
        n=$((n+1))
    done
    return 1
}
mkdir -p /lib/firmware
params=/sys/module/haptic_test/parameters
led=/sys/class/leds/vibrator
for pass in 1 2 3; do
    cases=0
    check insmod /aw862xx_haptic.ko
    check insmod /haptic-test.ko
    check bound 0
    # No DT, missing GPIO/calibration, unsupported ID, I2C failures/short
    # transfers, failed qualification, occupied fallback, missing I2C capability.
    for scenario in 12 2 3 4 5 6 7 8 9 11 14 15 16 17; do
        check select_case "$scenario"
        check bound 0
        check test ! -d "$led"
        check select_case 0
        # A subsequent real bind proves GPIO/devres unwind did not leak ownership.
        check select_case 1
        check bound 1
        check test -f "$led/activate"
        check select_case 0
        check test ! -d "$led"
    done
    check select_case 10
    check bound 1
    check test "$(cat "$params/original_address")" = 90
    check select_case 0
    check select_case 13
    check bound 1
    before=$(cat "$params/irq_reads")
    echo 1 >"$params/trigger"
    check test "$(cat "$params/irq_reads")" -gt "$before"
    check test -f "$led/rtp"
    check select_case 0
    check select_case 1
    check bound 1
    check cp /haptic-valid.bin /lib/firmware/aw8622x_haptic.bin
    echo 1 >"$led/ram_update"
    check wait_ram 1
    # A stale matching RAM image must not hide a failed write/read transfer.
    for fault in 1 2; do
        before=$(cat "$params/ram_faults")
        echo "$fault" >"$params/fault"
        echo 1 >"$led/ram_update"
        check wait_fault "$before"
        check ram_num 0
        echo 0 >"$params/fault"
        echo 1 >"$led/ram_update"
        check wait_ram 1
    done
    check test "$(cat "$params/ram_writes")" -gt 0
    # Invalid binary headers/checksums must never be written to chip RAM.
    for firmware in short bad-checksum overflow; do
        before=$(cat "$params/ram_writes")
        check cp "/haptic-$firmware.bin" /lib/firmware/aw8622x_haptic.bin
        echo 1 >"$led/ram_update"
        check wait_ram 0
        sleep 0.1
        check test "$(cat "$params/ram_writes")" = "$before"
    done
    check cp /haptic-valid.bin /lib/firmware/aw8622x_haptic.bin
    echo 1 >"$led/ram_update"
    check wait_ram 1
    echo 3 >"$led/activate_mode"
    echo 30 >"$led/duration"
    echo 1 >"$led/activate"
    sleep 0.1
    check grep -qx 0 "$led/state"
    # Teardown with timer/work active; no I2C accesses may survive remove.
    echo 3000 >"$led/duration"
    echo 1 >"$led/activate"
    check select_case 0
    check test ! -d "$led"
    before=$(cat "$params/transactions")
    sleep 0.15
    check test "$(cat "$params/transactions")" = "$before"
    # Missing firmware queues a retry. Driver unload must synchronously cancel it.
    check rm /lib/firmware/aw8622x_haptic.bin
    check select_case 1
    echo 1 >"$led/ram_update"
    sleep 0.1
    check rmmod aw862xx_haptic
    check bound 0
    check test ! -d "$led"
    before=$(cat "$params/transactions")
    sleep 1.2
    check test "$(cat "$params/transactions")" = "$before"
    check select_case 0
    check rmmod haptic_test
    echo "HAPTIC pass=$pass cases=$cases"
done
echo "HAPTIC result=$failures"
echo "DRIVERS result=$failures"
