#!/system/bin/sh
uname -r
for d in /sys/bus/i2c/devices/5-0053 /sys/bus/i2c/devices/6-0058; do echo "$d"; readlink "$d/driver"; done
for sample in 1 2 3; do
cat /proc/uptime
cat /sys/bus/i2c/devices/5-0053/recovery_status
for d in /sys/class/power_supply/battery /sys/class/power_supply/charger /sys/class/power_supply/primary_chg; do
 [ -d "$d" ] || continue; echo "$d"; for k in status online current_now voltage_now temp capacity usb_type input_current_limit constant_charge_current constant_charge_voltage; do if [ -r "$d/$k" ]; then echo "$k=$(cat "$d/$k")"; fi; done
done
[ "$sample" = 3 ] || sleep 5
done
ls -l /sys/class/timed_output/vibrator/enable /sys/class/leds/vibrator/activate
cat /sys/bus/i2c/devices/5-0053/recovery_status
led=/sys/class/leds/vibrator
cat "$led/ram_num"
if grep -qx 'ram_num = 5' "$led/ram_num"; then
 for ms in 40 20; do
  echo "click $ms"
  echo "$ms" > "$led/duration" && echo 1 > "$led/activate"
  sleep 2
  cat "$led/seq" "$led/gain"
 done
fi
grep -Ei 'rt9471|5-0053|haptic|6-0058' /proc/interrupts
dmesg | grep -iE 'rt9471|haptic_nv|aw862|addr: 58|ram data check|primary charger|power.?path|charger.*(error|fail)|plug.in|plug.out|cdp-block|mtk.ctd|BC1.2|config is|divider charger|vbus|jeita|charger_init_algo|charging_current|healthd: battery|deferred probe|unknown symbol'
