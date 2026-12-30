# SPDX-License-Identifier: GPL-2.0-only
set -e
insmod /tran_battery_aging.ko
base=/sys/bus/platform/devices/tran_battery_aging
for pass in 1 2 3; do
    insmod /remaining17-aging-test.ko
    [ "$(cat "$base/PLUG_TIMES")" = 37 ]
    [ "$(cat "$base/AGING_FG")" = 450 ]
    [ "$(cat "$base/ESTIMATE_RATE")" = 933 ]
    echo 0 >"$base/AGING_CALCULATE"
    [ "$(cat "$base/AGING_CALCULATE")" = 1000 ]
    echo 1000 >"$base/AGING_RESET"
    [ "$(cat "$base/AGING_RESET")" = 0 ]
    if echo 500 >"$base/AGING_CALCULATE"; then exit 1; fi
    if echo 1001 >"$base/AGING_RESET"; then exit 1; fi
    rmmod remaining17_aging_test
    [ ! -e "$base" ]
    echo "AGING pass=$pass"
done
rmmod tran_battery_aging
dmesg
echo 'DRIVERS result=0'
