# SPDX-License-Identifier: GPL-2.0-only
# Synthetic read-only ext4 on a RAM loop device, never physical storage.
echo 3 >/proc/sys/kernel/printk
check() {
    dir=/vendor/lib/modules
    param=/sys/module/read_ahead/parameters
    losetup /dev/block/loop2 /ra.ext4 || return 1
    mount -t ext4 -o ro /dev/block/loop2 /data || return 2
    for i in 1 2 3; do
        modprobe -a -d "$dir" read_ahead.ko || return 3
        [ "$(cat "$param/windows_reduced")" = 0 ] || return 4
        echo 3 >/proc/sys/vm/drop_caches || return 5
        for f in small medium large; do
            dd if="/data/$f" of=/dev/null bs=4096 status=none || return 6
        done
        [ "$(cat "$param/windows_reduced")" -gt 0 ] || return 7
        [ "$(cat "$param/prefetched_pages")" -gt 0 ] || return 8
        echo "RA reduced=$(cat "$param/windows_reduced") prefetched=$(cat "$param/prefetched_pages")"
        for f in windows_reduced prefetched_pages; do
            [ "$(stat -c '%a' "$param/$f")" = 444 ] || return 9
            if echo 1 >"$param/$f"; then return 10; fi
        done
        (cd /data && sha256sum -c /ra.sha256) || return 11
        rmmod read_ahead || return 12
        [ ! -e "$param" ] || return 13
    done
    umount -D /data && losetup -d /dev/block/loop2 || return 14
    return 0
}
check
echo "RA result=$?"
