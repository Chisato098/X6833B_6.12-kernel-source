# RAM-only guest with the matching kernel and scp-audio-iter-test.ko.
failures=0
for pass in 1 2 3; do
    insmod /scp-audio-iter-test.ko || failures=$((failures + 1))
    count=$(cat /sys/module/scp_audio_iter_test/parameters/cases)
    [ "$count" = 23325 ] || failures=$((failures + 1))
    echo "SCP-ITER pass=$pass cases=$count"
    if echo 0 >/sys/module/scp_audio_iter_test/parameters/cases 2>/dev/null; then
        failures=$((failures + 1))
    fi
    rmmod scp_audio_iter_test || failures=$((failures + 1))
    [ ! -d /sys/module/scp_audio_iter_test ] || failures=$((failures + 1))
done
dmesg | grep SCP-ITER
echo "DRIVERS result=$failures"
