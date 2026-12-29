# Guarded RAM-only PMIF request tests; never bind a PMIC or physical MMIO range.
[ "$(tr -d '\000' </proc/device-tree/model)" = linux,dummy-virt ] || exit 1
[ -d /proc/device-tree/spmi-pmif-fixture ] || exit 1
echo 3 >/proc/sys/kernel/printk
failures=0
check() {
    if ! "$@"; then
        echo "SPMI-PMIF FAIL $*"
        failures=$((failures+1))
    fi
}
check insmod /aee_aed.ko
check insmod /sec_debug.ko
check insmod /mrdump.ko
check insmod /spmi-mtk-pmif.ko
for pass in 1 2 3; do
    check insmod /spmi-pmif-test.ko
    params=/sys/module/spmi_pmif_test/parameters
    check test "$(cat "$params/failures")" = 0
    count=$(cat "$params/cases")
    check test "$count" -ge 4000
    check rmmod spmi_pmif_test
    echo "SPMI-PMIF pass=$pass cases=$count"
done
check rmmod spmi_mtk_pmif
check rmmod mrdump
check rmmod sec_debug
check rmmod aee_aed
echo "DRIVERS result=$failures"
