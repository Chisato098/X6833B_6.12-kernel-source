# SPDX-License-Identifier: GPL-2.0-only
# Append to check/cek.sh. No test image, module loader or reboot command.
[ "$boot_hash" = 6dd012c5bab2d720396d93278cb63ffef2a9d050fe3e0b297245ba23ba66065b ] || stop boot_a
[ "${btf:-}" = e0f33ac9327e0733e6d06fae39a446cd1865feda8379c0633d9e2958f3cebe61 ] || stop btf
[ "$(dlkm_sha256 /system/bin/toybox)" = 00c67dd0b656ad5727e497e9ee698f2d86bede633ce5840ca714ae1b12ea2179 ] || stop toybox
[ "$(dlkm_sha256 /system/bin/awk)" = bd5e2e31c5dab2b1f0cf6066347b6965eb7bbd6eae012fe5d0513fced604206f ] || stop awk
umask 077
export LC_ALL=C PATH=/system/bin
set -o pipefail
resolver=$(dlkm_sha256 /system/bin/modprobe 2>/dev/null) || resolver=missing
echo "modprobe_sha256=$resolver"
case "$resolver" in
    fcbb6411c1995b7ca1c79bfcd4431425d3edc7d0152747d8cc9d1200d5ca8bf7) echo modprobe=toolbox ;;
    61c443257c99f083450758c3dac9f0d32dd0ae50f7665efd4aff6c2798428c31) echo modprobe=toolbox_ramdisk ;;
    *) echo modprobe=unknown ;;
esac

# Return a unique existing logical device on this board's super partition.
# Reject changed, suspended, ambiguous and indirect mappings. Never create one.
mapping() (
    lp=$1
    base=
    for f in /sys/class/block/dm-*/dm/name; do
        [ -r "$f" ] && [ "$(cat "$f")" = "$lp" ] || continue
        [ -z "$base" ] || exit 1
        base=${f%/dm/name}
    done
    [ -n "$base" ] || exit 1
    name=${base##*/}
    echo "$name" | grep -Eq '^dm-[0-9]+$' || exit 1
    dev=/dev/block/$name
    [ -b "$dev" ] && [ ! -L "$dev" ] && [ "$(cat "$base/dm/suspended")" = 0 ] || exit 1
    pair=$(cat "$base/dev") || exit 1
    echo "$pair" | grep -Eq '^[0-9]+:[0-9]+$' || exit 1
    hex=$(echo "$pair" | awk -F: '{printf "%x:%x",$1,$2}') || exit 1
    [ -n "$hex" ] && [ "$(stat -c '%t:%T' "$dev")" = "$hex" ] || exit 1
    set -- "$base"/slaves/*
    [ "$#" = 1 ] && [ "$1" = "$base/slaves/sdc63" ] && [ -L "$1" ] || exit 1
    super=/sys/class/block/sdc63
    [ "$(readlink -f "$1")" = "$(readlink -f "$super")" ] &&
        [ "$(cat "$super/dev")" = 259:47 ] && grep -Fxq PARTNAME=super "$super/uevent" || exit 1
    sectors=$(cat "$base/size") || exit 1
    case "$sectors" in ''|0*|*[!0-9]*) exit 1 ;; esac
    case "$lp" in
        vendor_dlkm_a) [ "$sectors" = 73920 ] || exit 1 ;;
        vendor_a) [ "$sectors" -ge 2538136 ] && [ "$sectors" -le 2669208 ] || exit 1 ;;
        system_ext_a) [ "$sectors" -ge 2097152 ] && [ "$sectors" -le 5242880 ] || exit 1 ;;
        *) exit 1 ;;
    esac
    seq=$(cat "$base/diskseq") || exit 1
    case "$seq" in ''|0*|*[!0-9]*) exit 1 ;; esac
    echo "$dev $pair $seq"
)

dlkm=unknown
if ldmap=$(mapping vendor_dlkm_a); then
    lddev=${ldmap%% *}
    if digest=$(timeout 45 sha256sum "$lddev") && [ "$ldmap" = "$(mapping vendor_dlkm_a)" ]; then
        dlkm=${digest%% *}
    fi
fi
echo "vendor_dlkm_sha256=$dlkm"
case "$dlkm" in
    7f05c5678010f2b4a45a9dd770ba973a4ca3ffabb0f4c6847e553b2f6a97378e) echo vendor_dlkm_match=TEST1 ;;
    784a179826bbbc0e11e5f71d221f1f307a41d1c0ceb31d0eca1418af43aea3cf) echo vendor_dlkm_match=VCU2 ;;
    4bf408af4a2170dba2786a5187e41774a63308fabeec8db06ee87f9332ab6cbc) echo vendor_dlkm_match=stock_prefix_73920 ;;
    unknown) echo vendor_dlkm_match=unavailable ;;
    *) echo vendor_dlkm_match=other ;;
esac

for driver in mediatek_drm leds_mtk leds_mtk_pwm leds_mtk_disp panel_x6833b mtk_vcu mali_kbase; do
    if [ -d "/sys/module/$driver" ]; then echo "recovery_driver=$driver"; fi
done
for name in mtk-leds mtk_leds; do
    if [ -d "/sys/firmware/devicetree/base/soc/$name" ]; then echo "led_dt=$name"; fi
done
led=/sys/class/leds/lcd-backlight
if [ -r "$led/brightness" ]; then
    echo "recovery_led=$(readlink -f "$led/brightness")"
    ls -lZ "$led/brightness" 2>/dev/null || :
    for attr in brightness max_brightness; do
        if [ -r "$led/$attr" ]; then echo "recovery_$attr=$(cat "$led/$attr")"; fi
    done
else
    echo recovery_led=missing
fi
for f in /sys/class/drm/card*-DSI-*/status; do
    if [ -r "$f" ]; then echo "recovery_dsi=$(cat "$f")"; fi
done

# Filter on the device. Do not dump log buffers, kernel arguments, identifiers,
# crash memory, binaries or application data. Limit repeated vendor messages.
events() {
    awk -v src="$1" '
    function show(tag, text) {
        if (++hits[tag]<=12) {
            gsub(/[^ -~]/," ",text)
            print src ":" tag "=" substr(text,1,220)
        }
    }
    {
        l=tolower($0)
        if (match($0,/^\[ *[0-9]+\.[0-9]+\]/)) {
            stamp=substr($0,1,RLENGTH)
            if (first=="") first=stamp
        }
        if (l~/cmd_number 0xc058760a|unknown cmd 0xc058760a/) {getcount++;next}
        if (l~/cmd_number 0x40587600|unknown cmd 0x40587600/) {setcount++;next}
        if (l~/serial(no)?[ :=]|\/data\/|imei|imsi|android_id|token|password|ssid|account|https?:|[a-z0-9._-]+@[a-z0-9.-]+\.[a-z]+|cmdline:|command line:|bootargs:/) next
        if (l~/avc: *denied/ && l~/mtk_hal_light|hwcomposer|hal_graphics|surfaceflinger|brightness|mali0|lcd-backlight/) show("avc",$0)
        else if (l~/sys.trans_recovery_reboot|init.stucklogo.rc|reboot,tranrecovery|stucklogo.*(fail|timeout|reboot)/) show("reboot",$0)
        else if (l~/scp_timeout_times=|scp_reset_wait_timeout|scp a not enabled|scp_device_shutdown failed|scp_event_ready|scp ready|scp.*logger.*not init|vow check ioctl fail/) show("scp",$0)
        else if (l~/vendor[.]all[.]modules[.]ready|init[.]insmod|wait_for_prop.*modules[.]ready/) show("modules",$0)
        else if (l~/mtk_layering_rule|mtk_get_panels_info|copy_layer_info_from_disp|layering_rule_start|check_disp_info fail|get_all_connector_panel|drmioctl.*fail|drm_ioctl.*(error|fail)/) show("drm",$0)
        else if (l~/surfaceflinger|hwcomposer|graphics.composer|bootanim|zygote|system_server|gralloc|android.hardware.light|hal_graphics|libgles|libegl|mali|kbase|\/dev\/dri|mtk_drm|\[disp\]|\[vcu\]|vpud|vcodec|vendor_dlkm|insmod|modprobe|[.]ko:/ &&
                 l~/abort|error|fail|[ ]fault|segfault|crash|not found|not available|no such|cannot|could not|timeout|timed out|incompatible|invalid|unknown symbol|version of symbol|permission denied|unable|fatal|exited with|starting service|received signal [469]|received signal 11|signal (6|11) |>>>|no suitable|bad_alloc|bad_config/) show("boot",$0)
        else if (l~/kernel panic|watchdog: bug|oops: |call trace:|rcu: .*detected stalls/) show("kernel",stamp " kernel fault")
        else if (l~/fatal signal|fatal exception|abort message|cannot link executable|sigsegv|sigabrt/) show("fatal",stamp " crash marker")
    }
    END {
        if(first!="") print src ":window=" first ".." stamp
        print src ":lines=" NR ",vcu_get=" getcount+0 ",vcu_set=" setcount+0
        for (tag in hits) print src ":count_" tag "=" hits[tag]
    }'
}
records=0
for f in /sys/fs/pstore/console-ramoops-* /sys/fs/pstore/dmesg-ramoops-* /sys/fs/pstore/pmsg-ramoops-*; do
    [ -f "$f" ] && [ ! -L "$f" ] || continue
    records=$((records+1))
    echo "pstore=${f##*/} bytes=$(stat -c %s "$f")"
    case "${f##*/}" in
        console-ramoops-*|dmesg-ramoops-*) events "${f##*/}" < "$f" || echo previous_kernel=unavailable ;;
        pmsg-ramoops-0)
            if [ "$(dlkm_sha256 /system/bin/logcat 2>/dev/null)" = 5b735fe40dc3764fcc8d7cb93904d87f0db75970e8cfd77f0ad505c9a4efef71 ]; then
                timeout 12 logcat -L -d -b crash -b main -b system -v brief -s DEBUG:I libc:F linker:E AndroidRuntime:E SurfaceFlinger:I hwcomposer:I HWC:I EGL:I libEGL:I init:I stucklogo:I gralloc:I mali:I 2>/dev/null | events previous_android || echo previous_android=unavailable
            fi ;;
    esac
done
echo "pstore_files=$records"

# TEST9 has already checked the ROM pair. Never trigger its startup helper or
# change a device flag here. Optional EROFS inspection is per-process only.
rom=$(getprop sys.fox.d.rom 2>/dev/null) || rom=
vendor=$(getprop sys.fox.d.vendor 2>/dev/null) || vendor=
system=$(getprop sys.fox.d.system 2>/dev/null) || system=
if [ "$rom:$vendor:$system" = matched:hios-16.3-stable:matched ]; then
    echo rom=TEST9_HiOS_16.3
else
    echo rom=unconfirmed
    echo status=LAYAR2_SELESAI
    exit 0
fi
[ -d /tmp ] && [ ! -L /tmp ] || stop tmp
case "$(stat -f -c %t /tmp)" in
    1021994|01021994|0x1021994|858458f6|0x858458f6) ;;
    *) stop tmp_ram ;;
esac
ns=$(readlink /proc/self/ns/mnt) || stop namespace
root=$(mktemp -d /tmp/x6833b-layar.XXXXXXXX) || stop tmp
trap 'rmdir "$root"' EXIT
trap 'exit 1' HUP INT TERM
for lp in vendor_dlkm_a vendor_a system_ext_a; do
    if ! info=$(mapping "$lp"); then echo "${lp}_view=unavailable"; continue; fi
    set -- $info
    if [ "$lp" = vendor_dlkm_a ] && [ "$dlkm" = unknown ]; then echo vendor_dlkm_a_view=skip; continue; fi
    if [ "$(od -An -v -tx1 -j 1024 -N 4 "$1" 2>/dev/null | tr -d ' \r\n')" != e2e1f5e0 ]; then
        echo "${lp}_view=not_erofs"
        continue
    fi
    if timeout 75 unshare -m /system/bin/sh -c @ROM@ sh "$ns" "$root" "$lp" "$@" </dev/null; then
        [ "$info" = "$(mapping "$lp")" ] || stop mapping_changed
        echo "${lp}_view=ok"
    else
        echo "${lp}_view=unavailable"
    fi
done
trap - EXIT
rmdir "$root" || stop cleanup
echo status=LAYAR2_SELESAI
