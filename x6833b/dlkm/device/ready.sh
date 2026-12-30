# SPDX-License-Identifier: GPL-2.0-only
# Appended to the read-only TEST9 identity checks by package.py.
[ "$boot_hash" = 6dd012c5bab2d720396d93278cb63ffef2a9d050fe3e0b297245ba23ba66065b ] || stop boot_a
if [ -n "${btf:-}" ]; then
    [ "$btf" = e0f33ac9327e0733e6d06fae39a446cd1865feda8379c0633d9e2958f3cebe61 ] || stop btf
fi
grep -qw erofs /proc/filesystems || stop erofs
# The boot ramdisk can replace recovery's modprobe symlink at unpack time.
# Both exact Android toolbox builds were checked against the same -D report.
resolver=$(dlkm_sha256 /system/bin/modprobe 2>/dev/null) || resolver=missing
echo "modprobe_sha256=$resolver"
case "$resolver" in
    fcbb6411c1995b7ca1c79bfcd4431425d3edc7d0152747d8cc9d1200d5ca8bf7) echo modprobe=toolbox ;;
    61c443257c99f083450758c3dac9f0d32dd0ae50f7665efd4aff6c2798428c31) echo modprobe=toolbox_ramdisk ;;
    *) stop modprobe ;;
esac
[ "$(dlkm_sha256 /system/bin/sha256sum)" = 00c67dd0b656ad5727e497e9ee698f2d86bede633ce5840ca714ae1b12ea2179 ] || stop toybox
[ -c /dev/loop-control ] || stop loop_control
[ -d /tmp ] && [ ! -L /tmp ] || stop tmp
case "$(stat -f -c %t /tmp)" in
    1021994|01021994|0x1021994|858458f6|0x858458f6) ;;
    *) stop tmp_ram ;;
esac
awk '/^MemAvailable:/ && $2 >= 262144 { ok=1 } END {exit !ok}' /proc/meminfo || stop memory
echo 'status=TEST9_SIAP'
