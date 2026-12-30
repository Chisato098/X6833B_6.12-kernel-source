#!/system/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Run over adb shell -T sh -s. No files, mounts or module loads on the phone.
set -eu
stop() {
    echo "STOP=$1"
    exit 1
}
# In Android mksh, `hash` is a built-in alias for `alias -t`.
dlkm_sha256() {
    value=$(sha256sum "$1") || return 1
    echo "${value%% *}"
}
note() {
    od -An -tx1 -v "$1" | tr -d ' \r\n' | grep -Eo '040000001400000003000000474e5500[0-9a-f]{40}' | cut -c33-
}
echo 'uji=X6833B-DLKM-CHECK1'
[ "$(id -u)" = 0 ] || stop adb_recovery
[ "$(getprop ro.bootmode)" = recovery ] && [ -x /system/bin/recovery ] || stop recovery
case "$(getprop ro.product.device)" in X6833B|Infinix-X6833B) ;; *) stop model ;; esac
[ "$(getprop ro.boot.hardware)" = mt6789 ] || stop soc
slot=$(getprop ro.boot.slot_suffix)
echo "slot=$slot"
[ "$slot" = _a ] || stop slot
release=$(uname -r)
echo "release=$release"
[ "$release" = 6.12.121-android16-7-4k-x6833b-bsp ] || stop release
[ -r /test9-check.sh ] || stop test9
[ "$(dlkm_sha256 /test9-check.sh)" = eb910cb0ec712e1261ed38cf255f46f0797abe38f7fd074085edc45cb2fb4347 ] || stop test9
kernel=$(note /sys/kernel/notes)
mmc=$(note /sys/module/mtk_mmc/notes/.note.gnu.build-id)
echo "kernel_id=$kernel"
echo "mmc_id=$mmc"
[ "$kernel" = 79ccd7a1bd7024a859a16a5a68693f6c9b298723 ] || stop kernel_id
[ "$mmc" = 349e85047c4641090aaa25a00a2994927c989e93 ] || stop mmc_id
zram=$(dlkm_sha256 /lib/modules/zram.ko) || stop zram
echo "zram_sha256=$zram"
[ "$zram" = bfdb55a2b0ecd21f4a939521c4d0d6bf77e90e2d99fe9c88290c4ee3e6ebf10d ] || stop zram
if [ -r /sys/kernel/btf/vmlinux ]; then
    btf=$(dlkm_sha256 /sys/kernel/btf/vmlinux) || stop btf
    echo "btf_sha256=$btf"
fi
if grep -qw erofs /proc/filesystems; then echo erofs=1; else echo erofs=0; fi
if grep -q '^zram .* Live ' /proc/modules; then echo zram_live=1; else echo zram_live=0; fi
for name in zram mtk_gpueb vcp fair aw862xx_haptic fs3xxx_haptic shrink_slabd; do
    if grep -q "^$name .* Live " /proc/modules; then
        if [ -r "/sys/kernel/btf/$name" ]; then echo "${name}_btf=1"; else echo "${name}_btf=0"; fi
    fi
done
for path in /sys/class/block/dm-*/dm/name; do
    [ -r "$path" ] || continue
    case "$(cat "$path")" in
        vendor_dlkm_a) echo "vendor_dlkm_sectors=$(cat "${path%/dm/name}/size")" ;;
        odm_dlkm_a) echo "odm_dlkm_sectors=$(cat "${path%/dm/name}/size")" ;;
    esac
done
for part in boot_a vendor_boot_a; do
    path=/dev/block/by-name/$part
    [ -b "$path" ] || stop "$part"
    node=$(readlink -f "$path") || stop block
    echo "$node" | grep -Eq '^/dev/block/sd[a-z][0-9]+$' || stop block
    [ "$(cat /sys/class/block/"${node##*/}"/size)" = 131072 ] || stop size
    value=$(dlkm_sha256 "$path") || stop checksum
    if [ "$part" = boot_a ]; then boot_hash=$value; fi
    echo "${part}_sha256=$value"
done
[ "$value" = e431b3cdcef11b0bf2ca5ffd4a8811f368768e58456aa923f437bb449c1e421d ] || stop vendor_boot_a
echo 'status=TEST9_TERVERIFIKASI'
