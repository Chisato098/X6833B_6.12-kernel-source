#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Sourced only by ports_guest.py in a diskless guest.
cd /lib/modules
test "$(tr -d '\000' </proc/device-tree/model)" = linux,dummy-virt
mkdir /data
mount -t tmpfs -o size=192m none /tmp
cp /gc.f2fs /tmp/gc-sample
mknod /dev/loop0 b 7 0
losetup /dev/loop0 /tmp/gc-sample
# Small F2FS volumes default to in-place updates; retain obsolete blocks for GC.
mount -t f2fs -o mode=lfs,nodiscard,background_gc=off /dev/loop0 /data
gc=/sys/devices/gc-ram
p=/sys/module/dev_gc/parameters
e=/sys/module/defrag_gc_ko/parameters/event
proc=/proc/defrag_gc_status
service=/sys/bus/platform/devices/x6833b-ufs-maintenance
eq() {
    actual=$(cat "$1")
    if test "$actual" != "$2"; then
        echo "GC-FAIL:$1 got $actual expected $2"
        exit 11
    fi
}
refuse() {
    if (echo "$2" >"$1") 2>/dev/null; then
        echo "GC-FAIL:accepted $1 $2"
        exit 12
    fi
}
events() {
    for n in "$@"; do echo "$n" >"$e"; done
}
for pass in 1 2 3; do
    if test "$pass" = 1; then
        insmod dev_gc.ko
        insmod defrag_gc_ko.ko
    else
        insmod defrag_gc_ko.ko
        eq "$proc" off
        test ! -e "$service"
        insmod dev_gc.ko
    fi
    test -L "$service/driver"
    sha256sum /sys/kernel/btf/dev_gc /sys/kernel/btf/defrag_gc_ko
    eq "$proc" off
    if test "$ram" = 1; then
        eq "$gc/manual_gc" off
        eq "$gc/ufshid/manu_gc_hold" 2000
        eq "$gc/manual_gc_status" 0x00000000
        eq "$e" 0
        events 10
        refuse "$e" 11
        refuse "$gc/manual_gc" 4
        refuse "$gc/manu_gc_hold" 60001
        for err in 1 2 3 4 5 6 7 8 9; do
            echo "$err" >"$p/failure"
            refuse "$gc/manual_gc" 1
            eq "$p/holds" 0
            if test "$err" -lt 3; then eq "$gc/manual_gc" bkops; fi
        done
        echo 0 >"$p/failure"
        for value in 0 10 11; do
            echo "$value" >"$p/wear"
            refuse "$gc/manual_gc" 1
        done
        echo 5 >"$p/wear"
        echo 2 >"$gc/manual_gc"
        eq "$gc/ufshid/manual_gc_status" disabled
        refuse "$gc/manual_gc" 1
        echo 3 >"$gc/ufshid/manual_gc"
        eq "$p/writes" 0
        echo 1 >"$gc/manual_gc"
        eq "$gc/ufshid/manual_gc_status" 0x00000001
        eq "$proc" on
        eq "$p/holds" 1
        refuse "$gc/manual_gc" 1
        events 1 2 3 9
        eq "$e" 5
        events 0 9
        eq "$proc" on
        echo 0 >"$gc/ufshid/manual_gc"
        eq "$p/holds" 0
        eq "$p/writes" 2
        echo 10 >"$gc/manu_gc_hold"
        echo 1 >"$gc/manual_gc"
        usleep 100000
        eq "$p/holds" 0
        echo 2 >"$gc/manual_gc"
        echo 3 >"$gc/manual_gc"
        eq "$p/writes" 4
        events 2 3 9
        eq "$e" 0
        events 1 6 3 9
        eq "$e" 1
        events 2 4 9
        eq "$e" 2
        events 5 9
        eq "$e" 5
        events 0 9 1 2 3 0 9
        eq "$e" 0
        eq "$p/writes" 4
        events 1 2 3 9
        eq "$e" 4
        eq "$proc" on
        refuse "$gc/manual_gc" 0
        events 7 1 2 3 9
        eq "$e" 0
        eq "$p/holds" 0
        eq "$p/writes" 6
        events 8 1 2 3 9
        eq "$proc" on
        events 0 9
        eq "$proc" off
        eq "$p/writes" 8
        events 1 2 3 9
        echo 0 >"$p/active"
        events 9
        eq "$e" 5
        eq "$p/writes" 9
        events 0 9 1
    else
        test ! -e "$gc" && test ! -e "$e" && test ! -e "$p/failure" || exit 13
    fi
    if test "$pass" = 1; then
        /gc_client create
        if test "$ram" = 1; then
            events 9
            eq "$e" 4
            eq "$proc" on
            eq "$p/writes" 10
            events 0 9
            eq "$proc" off
            eq "$p/writes" 11
        fi
        umount /data
        mount -t f2fs -o ro,norecovery /dev/loop0 /data
        /gc_client verify
        umount /data
    fi
    if test "$ram" = 1; then
        echo 60000 >"$gc/manu_gc_hold"
        events 1 2 3 9
        eq "$e" 4
        eq "$p/holds" 1
        echo GC-RAM:$pass
    fi
    if test "$pass" = 2; then
        rmmod dev_gc
        eq "$proc" off
        test ! -e "$service"
        if test "$ram" = 1; then eq "$e" 0; fi
        rmmod defrag_gc_ko
    else
        rmmod defrag_gc_ko
        test ! -e "$service/driver"
        if test "$ram" = 1; then
            eq "$p/holds" 0
            eq "$gc/manual_gc" off
            echo 1 >"$gc/manual_gc"
        fi
        rmmod dev_gc
    fi
    test ! -e "$proc"
    test ! -e "$service"
    test ! -e "$gc"
    test ! -e /sys/module/dev_gc
    test ! -e /sys/module/defrag_gc_ko
    echo GC-RELOAD:$pass
done
losetup -d /dev/loop0
umount /tmp
echo GC-PASS
