# SPDX-License-Identifier: GPL-2.0-only
# The live tree here belongs to recovery. Match both ordered arrays, since
# even the same numeric value can mean another option on a different tree.
display=/sys/firmware/devicetree/base@NODE@
pq='?'
if regular "$display/helper-name" && regular "$display/helper-value" &&
   names=$(sha256sum "$display/helper-name" 2>/dev/null) && [ "${names%% *}" = '@NAMES@' ] &&
   values=$(sha256sum "$display/helper-value" 2>/dev/null); then
    case "${values%% *}" in
        @PQ@) pq=aktif ;;
        @RELAY@) pq=relay-TEST19 ;;
    esac
fi
echo "DT recovery: PQ=$pq"
icc=/sys/firmware/devicetree/base/soc/interconnect
count() {
    if regular "$icc/$1" && bytes=$(od -An -v -tu1 -N5 "$icc/$1" 2>/dev/null); then
        set -- $bytes
        if [ "$*" = '0 0 0 1' ]; then echo 1; return; fi
    fi
    echo '?'
}
echo "MMQoS Linux/MTK=$(count '#interconnect-cells')/$(count '#mtk-interconnect-cells')"

# Restrict the read to the slot A physical DTBO partition. Validate the
# by-name target, size, partition name and device number before and after.
dtbo_node() (
    node=$(readlink -f /dev/block/by-name/dtbo_a) || exit 1
    echo "$node" | grep -Eq '^/dev/block/sdc[0-9]+$' || exit 1
    base=/sys/class/block/${node##*/}
    [ -b "$node" ] && [ ! -L "$node" ] && [ "$(cat "$base/size")" = 16384 ] &&
        grep -Fxq PARTNAME=dtbo_a "$base/uevent" || exit 1
    pair=$(cat "$base/dev") || exit 1
    echo "$pair" | grep -Eq '^[0-9]+:[0-9]+$' || exit 1
    hex=$(echo "$pair" | awk -F: '{printf "%x:%x",$1,$2}') || exit 1
    [ -n "$hex" ] && [ "$(stat -c '%t:%T' "$node")" = "$hex" ] || exit 1
    echo "$node $pair"
)
stock='?'
if before=$(dtbo_node 2>/dev/null) && sum=$(timeout 20 sha256sum "${before%% *}" 2>/dev/null) &&
   [ "$before" = "$(dtbo_node 2>/dev/null)" ]; then
    case "${sum%% *}" in
        @DTBO@) stock=V753 ;;
        *) stock=lain ;;
    esac
fi
echo "dtbo_a=$stock"
