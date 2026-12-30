# SPDX-License-Identifier: GPL-2.0-only
# Input: od -An -v -tu2 on a little-endian ARM ELF. Match only the known
# display / VCU ioctl constants. A constant is a hint, not a runtime trace.
BEGIN {
    label[25669]="MTK_LAYERING_RULE";   sizes[25669]="136 168 332 368"
    label[25674]="MTK_GET_SESSION_INFO"; sizes[25674]="16 68"
    label[25678]="MTK_MML_GEM_SUBMIT";   sizes[25678]="544 720"
    label[25734]="MTK_GET_CHIST";        sizes[25734]="7268 7276"
    label[25754]="MTK_GET_PANELS_INFO";  sizes[25754]="20 28 32 48"
    label[30218]="VCU_GET";               sizes[30218]="72 88"
    label[30208]="VCU_SET";               sizes[30208]="72 88"
    if (bits!=32 && bits!=64) exit 2
}
function hit(low, high, how,    size,key) {
    if (!(low in label)) return
    size=high-(low==30208 ? 16384 : 49152)
    if (!index(" " sizes[low] " ", " " size " ")) return
    key=sprintf("%s,bytes=%d,cmd=0x%04x%04x,via=%s", label[low],size,high,low,how)
    count[key]++
}
function half(how, reg, upper, imm,    key) {
    key=how reg
    if (!upper) {
        value[key]=imm
        at[key]=pos
    } else if (key in at && pos-at[key]<=10) {
        hit(value[key],imm,how)
        delete at[key]
    }
}
{
    # Skip lines far from an allowed literal or MOVZ/MOVW low half. Retain
    # the last halfword because Thumb instructions can span two lines.
    if (/25669|25674|25678|25734|25754|30218|30208|2113[24]|5390[02]|5811[89]|6202[23]/)
        through=NR+3
    if (NR>through) {pos+=NF; prev=$NF+0; next}
    for (j=1; j<=NF; j++) {
        cur=$j+0
        ++pos
        if (pos%2==0) {
            if (prev in label) hit(prev,cur,"literal")
            if (bits==64) {
                # A64 MOVZ [WX]d, #low; MOVK [WX]d, #high, LSL #16.
                op=int(cur/32)
                if (op==660 || op==917 || op==1684 || op==1941) {
                    reg=prev%32
                    imm=(cur%32)*2048+int(prev/32)
                    if (reg!=31) half(op<1024 ? "w" : "x",reg,op%1024==917,imm)
                }
            } else {
                # ARM MOVW/MOVT, unconditional encoding.
                op=int(cur/16)
                if ((op==3632 || op==3636) && prev<61440)
                    half("arm",int(prev/4096),op==3636,(cur%16)*4096+prev%4096)
            }
        }
        if (bits==32 && pos>1 && cur<32768) {
            # Thumb-2 MOVW/MOVT: imm4:i:imm3:imm8, Rd in bits 11:8.
            op=int(prev/16)
            if (op==3876 || op==3884 || op==3940 || op==3948) {
                reg=int(cur/256)%16
                imm=(prev%16)*4096+(op>=3940)*2048+int(cur/4096)*256+cur%256
                if (reg<15) half("thumb",reg,op==3884 || op==3948,imm)
            }
        }
        prev=cur
    }
}
END {
    for (k in count) print "abi_hint=" k ",count=" count[k]
    if (!pos) exit 1
    print "abi_bytes=" pos*2
}
