# Disposable QEMU with a deliberately wrong DT model: no providers may register.
[ "$(tr -d '\000' </proc/device-tree/model)" = opencode,haptic-guard-negative ] || exit 1
grep -q ttyAMA0 /proc/cmdline || exit 1
failures=0
if insmod /haptic-test.ko; then failures=$((failures+1)); fi
if grep -q '^haptic_test ' /proc/modules; then failures=$((failures+1)); fi
for name in /sys/class/i2c-adapter/i2c-*/name; do
    [ ! -f "$name" ] || ! grep -q 'QEMU RAM haptic fixture' "$name" || failures=$((failures+1))
done
for name in /sys/class/gpio/gpiochip*/label; do
    [ ! -f "$name" ] || ! grep -qx haptic-test-gpio "$name" || failures=$((failures+1))
done
echo "DRIVERS result=$failures"
