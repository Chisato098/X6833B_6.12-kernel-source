# SPDX-License-Identifier: GPL-2.0-only
# Invoked by the RAM-only guest runner. Nothing is written to a phone.
echo 3 >/proc/sys/kernel/printk
nodes() {
    for name in tranlog_user tranlog_kernel tranlog_ctl tranlog_config tranlog_cloudctl tranlog_fixture; do
        dev=$(cat "/sys/class/misc/$name/dev") || return 1
        rm -f "/dev/$name"
        mknod "/dev/$name" c "${dev%:*}" "${dev#*:}" || return 2
        chmod 666 "/dev/$name" || return 3
    done
}
check() {
    for i in 1 2 3; do
        modprobe -a -d /vendor/lib/modules tranlog-test.ko || return 1
        nodes || return 2
        /tranlog-client || return 3
        rmmod tranlog_test || return 4
        rmmod transsion_tranlog || return 5
        for name in tranlog_user tranlog_kernel tranlog_ctl tranlog_config tranlog_cloudctl; do
            [ ! -d "/sys/class/misc/$name" ] || return 6
        done
        [ ! -d /sys/kernel/tranv ] || return 7
    done
    return 0
}
check
echo "TRANLOG result=$?"
