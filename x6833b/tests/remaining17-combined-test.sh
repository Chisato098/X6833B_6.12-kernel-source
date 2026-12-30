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
    if [ ! -f /remaining17-skip-core-tests ]; then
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
fi
if [ -f /stock-fingerprint-fixture.ko ] && [ "$failures" = 0 ]; then
    if insmod /stock-fingerprint-fixture.ko; then
        /stock-fingerprint-io || { failures=$((failures+1)); dmesg | tail -n 100; }
        echo 0 >/sys/module/stock_fingerprint_fixture/parameters/scenario || failures=$((failures+1))
        rmmod stock_fingerprint_fixture || failures=$((failures+1))
    else
        echo 'REMAINING17 FAIL fingerprint-fixture'
        failures=$((failures+1))
    fi
fi
if [ -f /remaining17-ovp-fixture.ko ] && [ "$failures" = 0 ]; then
    if insmod /remaining17-ovp-fixture.ko; then
        dmesg | grep 'REMAINING17-OVP cases=' | tail -n 1 | sed 's/.*REMAINING17-OVP/REMAINING17 ovp/'
        rmmod remaining17_ovp_fixture || failures=$((failures+1))
    else
        echo 'REMAINING17 FAIL ovp-fixture'
        failures=$((failures+1))
        dmesg | tail -n 100
    fi
fi
echo "REMAINING17 candidates=17 closure-loaded=$loaded"
# printk=3 suppresses nonfatal warnings on the console. Always capture the
# complete kernel ring so host validation cannot mistake a hidden WARN for PASS.
dmesg
echo "DRIVERS result=$failures"
