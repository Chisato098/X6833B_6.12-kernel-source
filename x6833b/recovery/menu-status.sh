# SPDX-License-Identifier: GPL-2.0-only
# /etc/fstab and the GUI Mount list use the same Can_Be_Mounted predicate.
# Restrict output to public mount labels, filesystem types and mount state.
if [ -f /etc/fstab ]; then
    awk '
        NR==FNR { if ($6 ~ /^ro(,|$)/) state[$5]="ro"; else state[$5]="rw"; next }
        $2 ~ /^\/(system_root|product|system_ext|vendor_root|vendor_dlkm|odm_dlkm|metadata_ro|persist_ro|tranfs|tr_[a-z_]+)$/ &&
        $3 ~ /^(ext4|erofs)$/ && $4 ~ /^(ro|rw)$/ {
            printf "Mount %s %s (%s) aktif=%s\n",$2,$3,$4,($2 in state ? state[$2] : "-")
        }' /proc/self/mountinfo /etc/fstab
else
    echo 'Mount: daftar belum siap'
fi
