# SPDX-License-Identifier: GPL-2.0-only
# Only use fixed labels, bounded decimal values and counters. Do not open user files.
present() {
    if [ -e "$1" ]; then echo 1; else echo 0; fi
}
number() {
    val=$(cat "$1" 2>/dev/null) || { echo '?'; return; }
    case "${val#-}" in ''|*[!0-9]*|??????????*) echo '?' ;; *) echo "$val" ;; esac
}
b=/sys/class/power_supply/battery
status=$(cat "$b/status" 2>/dev/null)
case "$status" in Charging|Discharging|Full|'Not charging'|Unknown) ;; *) status='?' ;; esac
health=$(cat "$b/health" 2>/dev/null)
case "$health" in Good|Cold|Overheat|Dead|'Over voltage'|'Unspecified failure'|Unknown) ;; *) health='?' ;; esac
echo "Baterai: %=$(number "$b/capacity") 0.1C=$(number "$b/temp") uV=$(number "$b/voltage_now") uA=$(number "$b/current_now")"
echo "Status=$status health=$health USB=$(number /sys/class/power_supply/usb/online) AC=$(number /sys/class/power_supply/ac/online)"
echo "BL=$(number /sys/class/leds/lcd-backlight/brightness)/$(number /sys/class/leds/lcd-backlight/max_brightness)"
dt=/sys/firmware/devicetree/base/soc
nxp='?'
case "$(od -An -v -tu1 -N10 "$dt/i2c@11015000/nfc_nxp@28/status" 2>/dev/null | awk '{$1=$1;print}')" in
    '111 107 97 121 0') nxp=1 ;;
    '100 105 115 97 98 108 101 100 0') nxp=0 ;;
esac
echo "DT: VBIF28=$(present "$dt/pwrap@10026000/mt6366/mt6358regulator/ldo-vbif28/regulator-always-on") PN553=$nxp"
echo "Dev: kamera=$(present /dev/kd_camera_hw) flash=$(present /dev/flashlight) torch=$(present /sys/devices/virtual/torch/torch/torch_level) NFC=$(present /dev/pn553)"
echo "Getar: timed=$(present /sys/class/timed_output/vibrator/enable) LED=$(present /sys/class/leds/vibrator/activate)"
echo "Blok: userdata=$(present /dev/block/by-name/userdata) SD=$(present /sys/class/block/mmcblk0) view=$(present /dev/block/fox-d-view)"
awk '$2=="/data" && ($3=="f2fs" || $3=="ext4") {fs=$3; rw=($4 ~ /(^|,)rw(,|$)/)}
     $2=="/metadata" {meta=1}
     $3=="fuse" && $2 ~ /^\/storage\/emulated(\/|$)/ {emu=1}
     END {print "Mount: data=" (fs ? fs : "?") " rw=" (fs ? rw+0 : "?") " metadata=" meta+0 " emulasi=" emu+0}' /proc/self/mounts
for service in vold fuelgauged fuelgauged_nvram cameraserver; do
    state=$(getprop "init.svc.$service" 2>/dev/null)
    case "$state" in running|stopped|restarting|stopping) ;; *) state='?' ;; esac
    echo "$service=$state"
done
