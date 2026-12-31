# SPDX-License-Identifier: GPL-2.0-only
# Keep the output independent of volume labels, UUIDs, user names and paths.
check_module() {
    case "$(note_hash "$1")" in
        "$2") echo TEST25 ;;
        '') echo '?' ;;
        *) echo lain ;;
    esac
}
echo "Modul: getar=$(check_module aw862xx_haptic @AW@) kalibrasi=$(check_module camera_eeprom @CAL@)"
echo "EEPROM: utama=$(present /dev/camera_eeprom0) depan=$(present /dev/camera_eeprom1)"
echo "Flash: utama=$(present /sys/class/torch/torch/torch_level) depan=$(present /sys/class/sub_torch/sub_torch/sub_torch_level)"
echo "I2C: AW8622X=$(present /sys/bus/i2c/devices/6-0058/driver) RT9471=$(present /sys/bus/i2c/devices/5-0053/driver) AW36515=$(present /sys/bus/i2c/devices/9-0063/driver) PN553=$(present /sys/bus/i2c/devices/3-0028/driver)"
crypto=$(getprop ro.crypto.type 2>/dev/null)
case "$crypto" in file|block) ;; *) crypto='?' ;; esac
ce=$(getprop sys.user.0.ce_available 2>/dev/null)
case "$ce" in true|false) ;; *) ce='?' ;; esac
echo "Enkripsi: tipe=$crypto CE0=$ce TEE=$(present /sys/class/trustonic_tee/mobicore-user)"
awk '$5=="/data" {for(i=7;i<NF;i++) if ($i=="-") {
         if ($(i+1)=="f2fs" || $(i+1)=="ext4") {
             data++; if ($(i+2) ~ /^\/dev\/block\/dm-[0-9]+$/) dm++
         }
         break
     }}
     $5 ~ /^\/mnt\/media_rw\/[^\/]+$/ {external++}
     $5 ~ /^\/mnt\/user\/[0-9]+\/emulated$/ {user++}
     END {print "Storage: data=" data+0 " dm=" dm+0 " eksternal=" external+0 " emulasi-user=" user+0}' /proc/self/mountinfo
echo "SD: ro=$(number /sys/class/block/mmcblk0/ro) part1=$(present /sys/class/block/mmcblk0p1)"
