#!/system/bin/sh
uname -r
for p in ro.boot.slot_suffix sys.fox.d.requested sys.fox.d.accepted sys.fox.d.stage sys.fox.d.reason sys.fox.d.detail sys.fox.d.system sys.fox.d.vendor sys.fox.d.rom init.svc.fox-stage init.svc.mobicore init.svc.vendor.keymint-trustonic init.svc.vendor.gatekeeper-1-0 init.svc.keystore2; do echo "$p=$(getprop "$p")"; done
sha256sum -c /e3-stage.sha256 2>&1 | grep -v ': OK$'
for f in /sys/kernel/notes /sys/module/mtk_mmc/notes/.note.gnu.build-id; do echo "$f"; od -An -tx1 -v "$f" | tr -d ' \r\n' | grep -Eo '040000001400000003000000474e5500[0-9a-f]{40}'; done
for f in /sys/class/block/dm-*/dm/name; do echo "$f $(cat "$f")"; done
awk '$2=="/data" || $2=="/metadata" || $2=="/vendor" || $2=="/sdcard" {print $1,$2,$3}' /proc/mounts
ls -ld /dev/block/fox-d-view /data/media /sdcard
echo 'Service checkpoints (counts only)'
logcat -d -b main -v raw -s TeeMcDaemon:I TlcKM:D HidlServiceManagement:I keystore2:I | awk '
/^TEE is ready,/ {tee++}
/^run: Start listening for request from STH2( |$)/ {sth++}
/^Daemon running( |$)/ {running++}
/^Read from Prop os_version/ {version++}
/^TEE_Configure exiting with 0$/ {configured++}
/^Registered android.hardware.gatekeeper@1.0::IGatekeeper/ {gk++}
/Shared secret negotiation concluded successfully/ {neg++}
END {print "tee",tee+0,"sth2",sth+0,"running",running+0,"version",version+0,"configured",configured+0,"gatekeeper",gk+0,"negotiated",neg+0}'
