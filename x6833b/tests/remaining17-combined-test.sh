# SPDX-License-Identifier: GPL-2.0-only
# Diskless virtual guest only; exact provider/candidate order was checked by host.
echo 3 >/proc/sys/kernel/printk
failures=0
loaded=0
while read -r name; do
    if insmod "/modules/$name" >/tmp/remaining17-load.out 2>&1; then
        loaded=$((loaded+1))
    else
        echo "REMAINING17 FAIL load=$name"
        cat /tmp/remaining17-load.out
        failures=$((failures+1))
        break
    fi
done </remaining17.load
if [ "$failures" = 0 ]; then
    while read -r name; do
        [ -d "/sys/module/$name" ] || { echo "REMAINING17 FAIL absent=$name"; failures=$((failures+1)); }
    done </remaining17.names
    for pass in 1 2 3; do
        if insmod /remaining17-autok-test.ko; then
            cases=$(cat /sys/module/remaining17_autok_test/parameters/cases)
            [ "$cases" -ge 300 ] || failures=$((failures+1))
            echo "REMAINING17 autok-pass=$pass cases=$cases"
            rmmod remaining17_autok_test || failures=$((failures+1))
        else
            echo "REMAINING17 FAIL actual-autok-pass=$pass"
            failures=$((failures+1))
            break
        fi
    done
    if [ -f /remaining17-class-test.ko ] && [ "$failures" = 0 ]; then
        for pass in 1 2 3; do
            if insmod /remaining17-class-test.ko; then
                cases=$(cat /sys/module/remaining17_class_test/parameters/cases)
                [ "$cases" -ge 100 ] || failures=$((failures+1))
                echo "REMAINING17 class-pass=$pass cases=$cases"
                rmmod remaining17_class_test || failures=$((failures+1))
            else
                echo "REMAINING17 FAIL class-pass=$pass"
                failures=$((failures+1))
                break
            fi
        done
    fi
fi
echo "REMAINING17 candidates=17 closure-loaded=$loaded"
echo "DRIVERS result=$failures"
