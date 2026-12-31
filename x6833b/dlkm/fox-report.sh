# SPDX-License-Identifier: GPL-2.0-only
# Part of the optional /cek11 report. The current recovery state is distinct
# from the previous boot in pstore. Only allow expected labels on the screen.
step=$(getprop sys.fox.d.stage)
case "$step" in
    discover|system|vendor|protect|daemon|hal|keystore|view|recovery) ;;
    *) step='?' ;;
esac
accepted=$(getprop sys.fox.d.accepted)
case "$accepted" in 0|1) ;; *) accepted='?' ;; esac
reason=$(getprop sys.fox.d.reason)
case "$reason" in
    '') reason=- ;;
    shell|kernel|modules|fstab|reader|board|version|watchdog|transport|ufs|system-map|vendor-map|\
    system-props|vendor-payload|property|busy|readonly|changed|daemon|hal|keystore|view-state|\
    mountns|publish|view-[0-9]|view-[0-9][0-9]|view-[12][0-9][0-9]) ;;
    *) reason='?' ;;
esac
echo "FOX: tahap=$step siap=$accepted stop=$reason"

# Inspect only the two 32-bit address cells in the current recovery DT. Report
# whether LK filled them. Only the kernel checks and maps the actual range.
cell() {
    bytes=$(od -An -v -t u1 -N 5 "/sys/firmware/devicetree/base/sspm@10400000/$1" 2>/dev/null) || {
        echo '?'; return
    }
    set -- $bytes
    if [ "$#" != 4 ]; then echo '?'
    elif [ "$*" = '0 0 0 0' ]; then echo 0
    else echo 1
    fi
}
echo "LK saat ini: 5.10=$(cell sspm_res_ram_start) 6.12=$(cell sspm-res-ram-start)"

# Only hash a pre-existing, unsuspended, exact-size vendor_dlkm_a mapping.
@MAPPING@
case "$dlkm" in
    @DLKM@) match=TEST14 ;;
    a808066bcc547a96821ddb5b29e071783abba6ac326687e5f3a89eb5056cfddf) match=TEST12-13 ;;
    784a179826bbbc0e11e5f71d221f1f307a41d1c0ceb31d0eca1418af43aea3cf) match=TEST2 ;;
    4bf408af4a2170dba2786a5187e41774a63308fabeec8db06ee87f9332ab6cbc) match=stock-73920 ;;
    unknown) match='?' ;;
    *) match=lain ;;
esac
echo "vendor_dlkm_a=$match"
