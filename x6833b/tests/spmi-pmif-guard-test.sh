[ ! -d /proc/device-tree/spmi-pmif-fixture ] || exit 1
failures=0
insmod /aee_aed.ko || failures=1
insmod /sec_debug.ko || failures=1
insmod /mrdump.ko || failures=1
insmod /spmi-mtk-pmif.ko || failures=1
if insmod /spmi-pmif-test.ko; then
    failures=1
    rmmod spmi_pmif_test
fi
[ ! -d /sys/module/spmi_pmif_test ] || failures=1
rmmod spmi_mtk_pmif || failures=1
rmmod mrdump || failures=1
rmmod sec_debug || failures=1
rmmod aee_aed || failures=1
echo "SPMI-PMIF guard-refused=$((1-failures))"
echo "DRIVERS result=$failures"
