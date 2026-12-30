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
abi() {
    rel=${1#"$root"/}
    case "$rel" in *[!a-zA-Z0-9_./@+-]*) return 0 ;; esac
    head=$(od -An -v -N 20 -tx1 "$1" | tr -d ' \r\n') || return 1
    case "$head" in
        7f454c46020101??????????????????0[23]00b700) bits=64 ;;
        7f454c46010101??????????????????0[23]002800) bits=32 ;;
        *) echo "abi_skip=$rel,header"; return 0 ;;
    esac
    length=$(stat -c %s "$1") || return 1
    case "$length" in ''|0*|*[!0-9]*) return 1 ;; esac
    [ "$length" -le 33554432 ] || { echo "abi_skip=$rel,size"; return 0; }
    n=$((length/2*2))
    if [ "$n" -gt 8388608 ]; then n=8388608; fi
    if [ "$n" -gt "$left" ]; then n=$left; fi
    if [ "$n" -lt 20 ]; then echo abi_limit=bytes; return 0; fi
    left=$((left-n))
    echo "abi_file=$rel,bits=$bits,size=$length,scan=$n"
    fingerprint "$1" || return 1
    od -An -v -tu2 -N "$n" "$1" | awk -v bits="$bits" @ABI@
}
case "$lp" in
    vendor_dlkm_a)
        for f in "$root"/lib/modules/modules.load "$root"/lib/modules/mtk-vcu.ko "$root"/lib/modules/mali_kbase*.ko "$root"/lib/modules/scp.ko; do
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
        for f in "$root"/etc/fstab.mt6789 "$root"/etc/init.insmod.mt6789.cfg "$root"/etc/ueventd*.rc \
            "$root"/etc/init/hw/init.mt6789.rc "$root"/etc/init/init.insmod*.rc "$root"/bin/init.insmod.sh; do
            regular "$f" || continue
            awk '/^[[:space:]]*#/ {next} /vendor_dlkm|odm_dlkm|modules[.]load|mtk[-_]leds|lcd-backlight|vendor[.]all[.]modules[.]ready|init[.]insmod|^modprobe[|]|modprobe -a|^insmod[|].*[.]ko/ {
                if (++n<=12) print "vendor_config=" substr($0,1,230)}' "$f"
        done
        for f in "$root"/lib/egl/libGLES_mali.so "$root"/lib64/egl/libGLES_mali.so; do
            regular "$f" || continue
            fingerprint "$f"
            echo "elf_class=$(od -An -j 4 -N 1 -tu1 "$f" | tr -d ' \r\n')"
            strings "$f" | grep -Eo 'r[0-9]{1,3}p[0-9]{1,2}(-[0-9a-z]{1,12})?' | awk '!a[$0]++ && ++n<=6 {print "mali_release=" $0}' || :
        done
        # Limit output, runtime and memory independently of vendor file sizes.
        # No ELF on the mounted partition is ever executed or loaded.
        left=25165824
        files=0
        for f in "$root"/lib64/hw/hwcomposer*.so "$root"/lib/hw/hwcomposer*.so \
            "$root"/lib64/lib*hwc*.so "$root"/lib/lib*hwc*.so \
            "$root"/bin/hw/*graphics.composer* "$root"/bin/*vpud* "$root"/bin/hw/*vpud* \
            "$root"/lib64/lib*disp*.so "$root"/lib/lib*disp*.so \
            "$root"/lib64/libdrm*.so "$root"/lib/libdrm*.so; do
            regular "$f" || continue
            [ "$files" -lt 20 ] && [ "$left" -gt 0 ] || { echo abi_limit=reached; break; }
            files=$((files+1))
            abi "$f" || echo abi_read=unavailable
        done
        echo "abi_files=$files" ;;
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
