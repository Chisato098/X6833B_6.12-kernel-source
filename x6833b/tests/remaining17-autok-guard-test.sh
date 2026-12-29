# SPDX-License-Identifier: GPL-2.0-only
echo 3 >/proc/sys/kernel/printk
failures=0
if [ -f /remaining17.load ]; then
    while read -r name; do
        insmod "/modules/$name" || failures=$((failures+1))
    done </remaining17.load
else
    insmod /mtk-mmc-autok.ko || failures=$((failures+1))
fi
if insmod /remaining17-autok-test.ko >/tmp/guard-result 2>&1; then
    echo "REMAINING17 FAIL unmarked guest accepted"
    failures=$((failures+1))
else
    grep -q 'Operation not permitted' /tmp/guard-result || failures=$((failures+1))
    echo 'REMAINING17 guard-refused=1'
fi
if [ -f /remaining17-class-test.ko ]; then
    if insmod /remaining17-class-test.ko >/tmp/class-guard-result 2>&1; then
        echo 'REMAINING17 FAIL unmarked class fixture accepted'
        failures=$((failures+1))
    else
        grep -q 'Operation not permitted' /tmp/class-guard-result || failures=$((failures+1))
        echo 'REMAINING17 class-guard-refused=1'
    fi
fi
echo "DRIVERS result=$failures"
