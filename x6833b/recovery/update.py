#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Apply the recovery changes to only the supplied X6833B OrangeFox D inputs."""
from pathlib import Path

HERE = Path(__file__).resolve().parent


def replace(text, old, new):
    if text.count(old) != 1:
        raise ValueError(f"expected one instance of {old!r}")
    return text.replace(old, new)


def update(name, data):
    old = data.decode()
    if name in ('fox-system', 'fox-vendor'):
        which = name.removeprefix('fox-')
        before = old[:old.index('check_mapping() {')]
        if which == 'system':
            before = before.replace('ambiguous-vendor', 'ambiguous-system').replace(
                'no-vendor-mapping', 'no-system-mapping')
        else:
            before = before[:before.index('# PC:')] + before[before.index('PATH='):]
        before = replace(before, '# dm numbers', f'lp={which}_a\n# dm numbers')
        sep = 'check_mapping 2>/dev/null || stop read-only-vendor-not-confirmed\n'
        if old.count(sep) != 1:
            raise ValueError(name)
        after = old.split(sep)[1].replace('check_mapping 2>/dev/null || stop mapping-changed',
                                          'check_mapping 2>/dev/null')
        return (before + (HERE / 'check-mapping.sh').read_text() + '\n' + after).encode()
    if name == 'init.custom.rc':
        return replace(old, '    timeout_period 65',
                       '    # The existing full vendor read has a 180 s deadline.\n'
                       '    timeout_period 255').replace('OrangeFox D.', 'OrangeFox E.').encode()
    if name == 'fox-stage':
        text = replace(old, 'stage() {', '''map_failure() {
    local detail
    detail=$(printf '%s\\n' "$report" | sed -n 's/^stop=//p')
    case "$detail" in
        ''|*[!a-z0-9-]*) detail=unknown ;;
    esac
    [ "${#detail}" -le 40 ] || detail=unknown
    setprop sys.fox.d.detail "$detail"
    stop_at "$1-map"
}

stage() {''')
        for lp in ('system', 'vendor'):
            text = replace(text, f'report=$(sh /fox-{lp}) || stop_at {lp}-map',
                           f'report=$(sh /fox-{lp} --protect) || map_failure {lp}')
        return text.encode()
    if name == 'cek':
        text = replace(old, 'X6833B OrangeFox D', 'X6833B OrangeFox E1')
        text = replace(text, 'reason=$(getprop sys.fox.d.reason)', '''reason=$(getprop sys.fox.d.reason)
case "$reason" in
    system-map|vendor-map)
        detail=$(getprop sys.fox.d.detail)
        case "$detail" in ''|*[!a-z0-9-]*) ;; *) echo "detail=$detail" ;; esac ;;
esac
case "$stage" in
    system|vendor|protect|daemon|hal|keystore|view|recovery)
        sectors=$(cat /sys/class/block/sdc63/size)
        case "$sectors" in ''|*[!0-9]*) ;; *) echo "super.sectors=$sectors" ;; esac
        for item in /sys/class/block/dm-*; do
            lp=$(cat "$item/dm/name")
            case "$lp" in system_a|vendor_a) ;; *) continue ;; esac
            ro=$(cat "$item/ro"); sectors=$(cat "$item/size")
            case "$ro" in 0|1) ;; *) continue ;; esac
            case "$sectors" in ''|*[!0-9]*) continue ;; esac
            printf '%s.ro=%s sectors=%s\\n' "$lp" "$ro" "$sectors"
        done ;;
esac''')
        return replace(text, "echo 'stop=belum-siap'", '''if [ "$(getprop init.svc.fox-stage)" = stopped ]; then
                echo 'stop=stage-exited'
            else
                echo 'stop=belum-siap'
            fi''').encode()
    raise ValueError(name)


if __name__ == '__main__':
    import sys
    src, dst = map(Path, sys.argv[1:])
    dst.mkdir(parents=True, exist_ok=True)
    for name in ['fox-stage', 'fox-system', 'fox-vendor', 'init.custom.rc', 'cek']:
        (dst / name).write_bytes(update(name, (src / name).read_bytes()))
