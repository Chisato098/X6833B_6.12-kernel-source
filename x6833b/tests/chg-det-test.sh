# Only in a disposable RAM guest. No charger hardware or physical storage.
[ "$(tr -d '\000' </proc/device-tree/model)" = linux,dummy-virt ] || exit 1
failures=0
for pass in 1 2 3; do
    insmod /mtk_chg_det.ko || failures=$((failures + 1))
    insmod /chg-det-test.ko || failures=$((failures + 1))
    count=$(cat /sys/module/chg_det_test/parameters/cases)
    [ "$count" = 322 ] || failures=$((failures + 1))
    echo "CHG-DET pass=$pass cases=$count"
    rmmod chg_det_test || failures=$((failures + 1))
    rmmod mtk_chg_det || failures=$((failures + 1))
    [ ! -e /sys/class/power_supply/mtk_charger_type ] || failures=$((failures + 1))
done
dmesg | grep 'CHG-DET cases='
echo "DRIVERS result=$failures"
