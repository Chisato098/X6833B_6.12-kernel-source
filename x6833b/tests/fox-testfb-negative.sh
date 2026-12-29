# Disposable QEMU guest with an explicitly WRONG model to exercise the DT guard.
failures=0
[ "$(tr -d '\000' </proc/device-tree/model)" = opencode,display-guard-negative ] || exit 1
grep -q ttyAMA0 /proc/cmdline || exit 1
if insmod /fox-testfb.ko; then
    echo 'FAIL RAM display accepted a non-QEMU DT model'
    failures=$((failures+1))
fi
[ ! -e /sys/class/misc/fox_testfb ] || failures=$((failures+1))
if grep -q '^fox_testfb ' /proc/modules; then failures=$((failures+1)); fi
echo "DRIVERS result=$failures"
