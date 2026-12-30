#!/system/bin/sh
cd /lib/modules || exit 1
sha256sum -c port17.sha256 || exit 1
while read sum file; do
 name=$(echo "${file%.ko}" | tr '-' '_')
 if grep -q "^$name " /proc/modules; then echo "$file loaded"; else echo "$file available"; fi
done < port17.sha256
cat /sys/class/power_supply/battery/status /sys/class/power_supply/battery/current_now /sys/class/leds/vibrator/ram_num
