#!/system/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Diskless QEMU only. Both input modules contain the real implementation.
[ "$(tr -d '\000' </proc/device-tree/model)" = linux,dummy-virt ] || exit 1
grep -q ttyAMA0 /proc/cmdline || exit 1
failures=0
for variant in before after; do
    expected=$(cat /tkv-$variant.expect)
    count=0
    for cycle in 1 2 3; do
        [ ! -e /proc/tkv ] || failures=$((failures+1))
        if insmod /tkv-$variant.ko; then
            if [ "$expected" != pass ]; then failures=$((failures+1)); fi
            [ -f /proc/tkv ] || failures=$((failures+1))
            [ "$(cat /proc/tkv)" = 'fixture=reserved-memory' ] || failures=$((failures+1))
            [ "$(stat -c %a /proc/tkv)" = 444 ] || failures=$((failures+1))
            if echo changed >/proc/tkv; then failures=$((failures+1)); fi
            rmmod tkv || failures=$((failures+1))
        else
            if [ "$expected" != fail ]; then failures=$((failures+1)); fi
        fi
        [ ! -e /proc/tkv ] || failures=$((failures+1))
        if grep -q '^tkv ' /proc/modules; then failures=$((failures+1)); fi
        count=$((count+1))
    done
    echo "TKV-CHECK $variant expected=$expected reloads=$count"
done
echo "DRIVERS result=$failures"
