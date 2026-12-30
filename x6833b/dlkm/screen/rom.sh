# SPDX-License-Identifier: GPL-2.0-only
# Compiled into the shell script as a quoted argument to the TEST9 mksh.
set -eu
set -o pipefail
parent=$1 root=$2 lp=$3 dev=$4 pair=$5 seq=$6
here=$(readlink /proc/self/ns/mnt) || exit 1
[ -n "$here" ] && [ "$parent" != "$here" ] || exit 1
mount -o rprivate none / || exit 1
awk '$5=="/" {seen=1} / shared:| master:/ {bad=1} END {exit !(seen && !bad)}' /proc/self/mountinfo || exit 1
base=/sys/class/block/${dev##*/}
[ "$(cat "$base/dm/name")" = "$lp" ] && [ "$(cat "$base/diskseq")" = "$seq" ] &&
    [ "$(cat "$base/dev")" = "$pair" ] && [ "$(cat "$base/dm/suspended")" = 0 ] || exit 1
mount -t erofs -o ro,nosuid,nodev,noexec "$dev" "$root" || exit 1
trap 'umount "$root"' EXIT
awk -v root="$root" -v pair="$pair" '
    $5==root && $3==pair && $4=="/" && $0~/ - erofs / && $6~/^ro,/ &&
        $6~/(^|,)nosuid(,|$)/ && $6~/(^|,)nodev(,|$)/ && $6~/(^|,)noexec(,|$)/ {found++}
    END {exit found!=1}' /proc/self/mountinfo || exit 1
# Restrict reads to real files in this EROFS mount, including parent directories.
regular() {
    [ "$(readlink -f "$1" 2>/dev/null)" = "$1" ] && [ -f "$1" ] && [ ! -L "$1" ]
}
fingerprint() {
    line=$(sha256sum "$1") || return 1
    echo "$lp:${1#"$root"/}=${line%% *}"
}
case "$lp" in
    vendor_dlkm_a)
        for f in "$root"/lib/modules/modules.load "$root"/lib/modules/mtk-vcu.ko "$root"/lib/modules/mali_kbase*.ko; do
            regular "$f" || continue
            fingerprint "$f"
        done ;;
    vendor_a)
        for f in "$root"/etc/selinux/vendor_sepolicy.cil "$root"/etc/selinux/vendor_file_contexts; do
            regular "$f" || continue
            fingerprint "$f"
            awk '/lcd-backlight|mtk[-_]leds|genfscon sysfs .*backlight|mtk_hal_light .*sysfs.*(led|light)/ {
                if (++n<=18) print "led_policy=" substr($0,1,300)} END {print "led_rules=" n+0}' "$f"
        done
        for f in "$root"/etc/fstab.mt6789 "$root"/etc/init.insmod.mt6789.cfg "$root"/etc/ueventd.rc; do
            regular "$f" || continue
            awk '/^[[:space:]]*#/ {next} /vendor_dlkm|odm_dlkm|modules.load|mtk[-_]leds|lcd-backlight/ {
                if (++n<=12) print "vendor_config=" substr($0,1,230)}' "$f"
        done
        for f in "$root"/lib*/egl/libGLES_mali.so "$root"/lib*/hw/hwcomposer*.so "$root"/lib*/libhwcomposer*.so "$root"/bin/hw/*graphics.composer* "$root"/bin/*vpud* "$root"/bin/hw/*vpud*; do
            regular "$f" || continue
            fingerprint "$f"
            echo "elf_class=$(od -An -j 4 -N 1 -tu1 "$f" | tr -d ' \r\n')"
            case "$f" in
                */libGLES_mali.so)
                    strings "$f" | grep -Eo 'r[0-9]{1,3}p[0-9]{1,2}(-[0-9a-z]{1,12})?' | awk '!a[$0]++ && ++n<=6 {print "mali_release=" $0}' || : ;;
            esac
        done ;;
    system_ext_a)
        f=$root/etc/init/init.stucklogo.rc
        if regular "$f"; then
            fingerprint "$f"
            awk '/^[[:space:]]*(service |on |start |stop |class |oneshot|disabled|setprop |restart )/ && /stucklogo|boot_completed|bootanim|sys.trans_recovery_reboot|sys.powerctl|zygote|surfaceflinger|oneshot|disabled/ {
                if (++n<=30) print "boot_rule:" NR "=" substr($0,1,190)}' "$f"
        else echo stucklogo_rc=missing; fi ;;
    *) exit 1 ;;
esac
trap - EXIT
umount "$root"
