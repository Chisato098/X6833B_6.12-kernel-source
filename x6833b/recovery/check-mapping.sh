# SPDX-License-Identifier: GPL-2.0-only
# Shared by the system and vendor probes. Only the init stage requests a
# transient RO flag. Running the probes without arguments is diagnostic.
action=check
case "${1:-}" in
    '') ;;
    --protect) action=protect ;;
    *) stop arguments ;;
esac
cap=$(cat "$super/size" 2>/dev/null)
case "$cap" in ''|0*|*[!0-9]*) stop super-size ;; esac

check_mapping() {
    [ "$(readlink -f "$dm")" = "/sys/devices/virtual/block/$name" ] || stop mapper-path
    [ "$(cat "$dm/dm/name")" = "$lp" ] || stop mapper-name
    [ "$(cat "$dm/dm/suspended")" = 0 ] || stop suspended
    [ "$(cat "$dm/diskseq")" = "$seq" ] && [ "$(cat "$dm/dev")" = "$dev" ] &&
    [ "$(cat "$dm/size")" = "$size" ] || stop mapper-changed
    set -- "$dm"/slaves/*
    [ "$#" = 1 ] && [ -L "$1" ] && [ "$1" = "$dm/slaves/sdc63" ] &&
    [ "$(readlink -f "$1")" = "$(readlink -f "$super")" ] || stop mapper-slaves
    case "$(readlink -f "$super")" in
        */11270000.ufshci/*/block/sdc/sdc63) ;;
        *) stop super-path ;;
    esac
    grep -Fxq 'PARTNAME=super' "$super/uevent" &&
    [ "$(cat "$super/partition")" = 63 ] && [ "$(cat "$super/dev")" = 259:47 ] &&
    [ "$(cat "$super/size")" = "$cap" ] || stop super-identity
    [ -b "$node" ] && [ ! -L "$node" ] &&
    [ "$(stat -c '%t:%T' "$node")" = "$hexdev" ] || stop mapper-node
    # A mounted LP must already be read-only EROFS. Never change an RW mount.
    awk -v target="$dev" '
        $3 == target {
            if ($6 !~ /(^|,)ro(,|$)/) exit 1
            for (i=7; i<=NF && $i!="-"; i++);
            if (i+3>NF || $(i+1)!="erofs" || $(i+3)!~ /(^|,)ro(,|$)/) exit 1
        }
        END { if (!NR) exit 1 }' /proc/self/mountinfo || stop mapper-mount
    probe=$(/fox-lp "$action" "$lp" "$seq" "$size" "$cap" <&3) || {
        case "$probe" in
            arguments|super-size|super-device|descriptor|control|linear|writable|protect) stop "$probe" ;;
            *) stop lp-helper ;;
        esac
    }
    [ -n "$probe" ] && [ "$(cat "$dm/ro")" = 1 ] || stop mapper-ro
    [ -z "${generation:-}" ] || [ "$probe" = "$generation" ] || stop mapper-changed
    generation=$probe
    action=check
}

prefix_hash() (
    # Reopen from byte zero for each pass. Verify the same logical disk, DM
    # generation and backing extents before feeding the existing SHA256 applet.
    exec 3< "$node"
    [ "$(stat -Lc '%t:%T' /proc/self/fd/0 <&3)" = "$hexdev" ] || exit 1
    check_mapping >/dev/null || exit 1
    timeout 180 head -c "$1" <&3 | sha256sum
)

generation=
[ -b "$node" ] && [ ! -L "$node" ] || stop mapper-node
exec 3< "$node"
check_mapping 2>/dev/null
