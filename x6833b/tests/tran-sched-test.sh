[ "$(tr -d '\000' </proc/device-tree/model)" = linux,dummy-virt ] || exit 1
[ -d /proc/device-tree/tran-sched-fixture ] || exit 1
failures=0
check() {
    if ! "$@"; then
        echo "TRAN-SCHED FAIL $*"
        failures=$((failures+1))
    fi
}
check insmod /fair.ko
check insmod /tran-sched-probe.ko
check /tran-sched-io
check rmmod tran_sched_probe
# Restricted vendor hooks cannot be unregistered. Ordinary unload must fail,
# never leave a freed text address in the scheduler (the stock cleanup did).
if rmmod fair; then
    echo "TRAN-SCHED FAIL restricted hook owner unloaded"
    failures=$((failures+1))
fi
check test -d /sys/module/fair
echo "DRIVERS result=$failures"
