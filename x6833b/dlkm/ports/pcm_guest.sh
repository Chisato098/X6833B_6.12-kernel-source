# SPDX-License-Identifier: GPL-2.0-only
# Only sourced in the guest with both RAM mailbox and speaker nodes enabled.
test -e /proc/device-tree/x6833b,speaker-ram
driver=/sys/bus/platform/drivers/snd_scp_audio
node=/sys/bus/platform/devices/snd_scp_audio
for pass in 1 2 3; do
    insmod mtk-scp-audio.ko
    sha256sum /sys/kernel/btf/mtk_scp_audio
    test -e "$node/driver"
    if test "$pass" = 1; then
        echo snd_scp_audio >"$driver/unbind"
        insmod /virt-speaker.ko mode=1
        if echo snd_scp_audio >"$driver/bind"; then exit 20; fi
        test ! -e "$node/driver"
        rmmod virt_speaker
        echo snd_scp_audio >"$driver/bind"
        insmod /virt-speaker.ko mode=2
        echo snd_scp_audio >"$driver/unbind"
        if echo snd_scp_audio >"$driver/bind"; then exit 21; fi
        test ! -e "$node/driver"
        rmmod virt_speaker
        echo snd_scp_audio >"$driver/bind"
    fi
    insmod /virt-speaker.ko
    key=$(cat /sys/class/sound/controlC0/dev)
    mknod /dev/ctl c "${key%:*}" "${key#*:}"
    key=$(cat /sys/class/sound/pcmC0D0p/dev)
    mknod /dev/pcm c "${key%:*}" "${key#*:}"
    timeout 30 /pcm
    rm /dev/ctl /dev/pcm
    rmmod virt_speaker
    test ! -e /sys/class/sound/pcmC0D0p
    rmmod mtk_scp_audio
    test ! -e "$node/driver"
    test ! -e "$driver"
    echo SCP-AUDIO:$pass
done
