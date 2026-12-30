# SPDX-License-Identifier: GPL-2.0-only
# Appended after ready.sh. All temporary payloads are kept under RAM-backed /tmp.
case "$#:${1:-}" in
    0:) mode=read ;;
    1:--modul) mode=modules ;;
    *) stop opsi ;;
esac
echo "mode=$mode"
umask 077
cd "$(dirname "$0")" || stop folder
work=$(mktemp -d /tmp/x6833b-ro.XXXXXXXX) || stop tmp
cleanup() {
    rm -f "$work/probe" "$work/payload.sha256" "$work/modul.ram.gz" "$work/vendor_dlkm.test" "$work/early.load"
    if [ -d "$work/root" ]; then rmdir "$work/root"; fi
    rmdir "$work"
}
trap 'cleanup' EXIT
trap 'exit 1' HUP INT TERM
for f in probe payload.sha256 modul.ram.gz early.load; do
    [ -f "$f" ] && [ ! -L "$f" ] || stop "$f"
    cp "$f" "$work/$f" || stop salin_ram
done
cd "$work" || stop folder_ram
[ "$(dlkm_sha256 probe)" = @PROBE@ ] || stop hash_probe
[ "$(dlkm_sha256 payload.sha256)" = @PAYLOAD@ ] || stop hash_manifest
[ "$(dlkm_sha256 early.load)" = @EARLY@ ] || stop hash_early
[ "$(dlkm_sha256 modul.ram.gz)" = @GZIP@ ] || stop hash_archive
/system/bin/toybox gzip -dc < modul.ram.gz > vendor_dlkm.test || stop decompress_ram
[ "$(dlkm_sha256 vendor_dlkm.test)" = @IMAGE@ ] || stop hash_image
echo 'image_sha256=@IMAGE@'
awk -v mode="$mode" 'NR==FNR { if ($5=="Live") live[$1]=1; next }
    { key=$1; sub(/\.ko$/, "", key); gsub(/-/, "_", key); want++;
      if(live[key]) { found++ } else { print "early_missing=" key } }
    END { print "early_live=" (found+0) "/" want;
          if (mode=="modules" && (found!=186 || want!=186)) exit 1 }' \
    /proc/modules early.load || stop early_modules
mapped=0
for f in /sys/class/block/dm-*/dm/name; do
    [ -r "$f" ] || continue
    [ "$(cat "$f")" = vendor_dlkm_a ] || continue
    base=${f%/dm/name}
    dev=/dev/block/${base##*/}
    size=$(cat "$base/size")
    mapped=1
    echo "vendor_dlkm_ro=$(cat "$base/ro")"
    if [ -b "$dev" ] && [ "$size" -ge 8192 ] && [ "$size" -le 524288 ]; then
        digest=$(dlkm_sha256 "$dev") || stop vendor_dlkm_read
        echo "vendor_dlkm_sha256=$digest"
    fi
done
echo "vendor_dlkm_mapped=$mapped"
# OrangeFox may not create a vendor_dlkm mapping. Ask liblp for just the
# slot-A extent count and size, without creating a mapping or saving the dump.
if [ "$mapped" = 0 ] && [ -b /dev/block/by-name/super ] && [ -x /system/bin/lpdump ]; then
    /system/bin/timeout 10 /system/bin/lpdump --slot=0 /dev/block/by-name/super 2>/dev/null |
        awk '$1=="Name:" { target=($2=="vendor_dlkm_a"); next }
             target && $1~/^[0-9]+$/ && $2==".." && $3~/^[0-9]+$/ && $4=="linear" {
                 if ($1+0 != total || $3+0 < total) invalid=1;
                 total=$3+1; count++ }
             END { if(count && !invalid) print "vendor_dlkm_lp_sectors=" total;
                   else print "vendor_dlkm_lp_sectors=unknown" }'
fi
chmod 700 probe || stop mode
if [ "$mode" = modules ]; then
    [ "$(cat /proc/sys/kernel/modules_disabled)" = 0 ] || stop modules_disabled
    ./probe --modul || stop uji_modul
else
    ./probe || stop uji_erofs
fi
cd /tmp
trap - EXIT
cleanup || stop cleanup
if [ "$mode" = modules ]; then
    echo 'status=DLKM_TEST2_MODUL_OK'
else
    echo 'status=DLKM_TEST2_FS_OK'
fi
