# X6833B vendor_dlkm: LAYAR2 and TEST2 RAM

Target: `6.12.121-android16-7-4k-x6833b-bsp`, build ID
`79ccd7a1bd7024a859a16a5a68693f6c9b298723`, OrangeFox TEST9, slot `_a`.
**Do not flash either ZIP or any extracted payload.** Preserve the working
recovery and collect evidence before rebooting. Neither package installs an
Android fix. Both have Indonesian instructions:

1. [LAYAR2](https://gofile.io/d/XOBHgFr3), 9,806 bytes — [instructions](screen/BACA-DULU.txt).
   From an authorized PC in the extracted folder, use
   `adb shell -T sh -s < layar2.sh > layar2.txt` in cmd.exe or a POSIX shell.
   Review the filtered report before sharing it. This ZIP contains no image.
   Keep `layar.txt` if you ran [LAYAR1](https://gofile.io/d/0J30uNxv) earlier.
2. [DLKM TEST2 RAM](https://gofile.io/d/ujozOOZY), 9,310,753 bytes — [instructions](device/BACA-DULU.txt).
   Run `python3 uji.py` or `py -3 uji.py` in a separate directory only after
   collecting the first report. The default filesystem test loads no modules.

| SHA-256 | Value |
| --- | --- |
| LAYAR2 ZIP | `7c83497cdd1482e917f937eb1677f844b54f5aa17c284cfa0e265a68040a5792` |
| LAYAR1 ZIP | `712947237391cfa8ed89ead7d07735bd07cc3acf0e76fadfd1a588a46be88e29` |
| TEST2 RAM ZIP | `b1657af071ce848acdbae1cc549f9bc6531aeed4c892fc152d19bc4243c834f1` |
| TEST2 uncompressed RAM image | `784a179826bbbc0e11e5f71d221f1f307a41d1c0ceb31d0eca1418af43aea3cf` |
| TEST1 image, for comparison only | `7f05c5678010f2b4a45a9dd770ba973a4ca3ffabb0f4c6847e553b2f6a97378e` |

## Android boot evidence

The recovery check reached `STOP=modprobe` before testing the TEST1 payload.
The separate Android console record spans 54.341–61.523 seconds. At 54.928 s
init processed `sys.trans_recovery_reboot=1` from `init.stucklogo.rc:19`.
The visible starts of SurfaceFlinger, zygote and the composer follow that
action. Init accepted `reboot,tranRecovery` at 54.967 s. The light HAL denial
on `brightness` (55.015 s) and the SCP timeout report (58.081 s) occur during
shutdown. The record does not establish what failed earlier or which late
image was installed. No change to the reboot policy, SELinux or AVB is made.

LAYAR2 compares the installed partition hash and resolver, checks backlight
paths, and filters pstore on the device. After TEST9 confirms the ROM, it can
inspect selected EROFS files on existing mappings using private read-only
mounts. Missing evidence is reported. The diskless test uses the exact TEST9
shell tools and TEST1 image, synthetic ROM files, console and Android pmsg
records. It checks the map, slot, ROM, filtering and mount cleanup.

The `abi_hint` lines report selected ioctl constants in ARM32 or ARM64 vendor
files. The detector recognizes aligned literals and nearby MOVW/MOVT or
MOVZ/MOVK pairs in the same register. It reads up to 8 MiB per file, 24 MiB
in total and 20 files. A match may be unused data. Indirect calls, other
instruction sequences and files outside those limits can be missed. Read the
preceding `abi_file` for the bitness: 168 bytes may mean a stock ARM64 layer
request or a BSP compat request. No vendor ELF is executed by the diagnostic.

## Display experiment (QEMU only)

The 5.10 `mediatek-drm.ko` has 62 ioctl descriptors and the 6.12 version has
47. Of the 29 shared slots, five use different sizes. `drm_lab.py` resolves
the ELF names and checks the layouts against the two original objects.

| Request | Stock / BSP ARM64 bytes | Lab handling |
| --- | --- | --- |
| `MTK_LAYERING_RULE` | 168 / 368 | Translate request, layer arrays (60 / 72 bytes) and results. |
| `MTK_GET_PANELS_INFO` | 32 / 48 | Count and fill IDs and 64-byte names using kernel-owned buffers. |
| `MTK_GET_SESSION_INFO` | 16 / 68 | Use the DRM core's zero extension and bounded copyback. |
| `MTK_GET_CHIST` | 7268 / 7276 | Same prefix handling. |
| `MTK_MML_GEM_SUBMIT` | 544 / 720 | Reject the old submission. Primary MML is off in the checked DT. |

The normal build does not select `X6833B_DRM_LEGACY`. The isolated target
keeps all 110 exports, 26 dependencies and the 47 BSP descriptors and flags.
It adds one versioned import, `drm_ioctl_kernel`, to apply the device and
access checks before reading legacy pointers. The 33 stock-only commands
remain outside the experiment. No old MML buffer is dereferenced.

The guest uses the same converter with Linux DRM and virtual panel/layer
callbacks. The eight tests run from ARM32 and ARM64 clients with guard pages,
including permission checks, sizes, invalid input, padding, pointers and
copyback. The separate full-load simulation substitutes only the first-stage
`lib/modules/mediatek-drm.ko` in a temporary initramfs and checks runtime BTF.
The kernel and TEST2 payload are unchanged. The load results match TEST2,
including the ten late failures. Neither test exercises the physical panel,
firmware, Android compositor or backlight. No DRM trial belongs in TEST9.

## VCU compatibility

The console contains 1,162 GET and two SET errors for the 88-byte MediaTek
messages (`0xc058760a`, `0x40587600`). The stock module and 6.12 BSP disagree
on the buffer capacity. The driver now accepts both 88- and 72-byte messages
on the native and compat paths. The in-kernel codec interface stays at 64
payload bytes. The board build preserves all original import CRCs, all 16
exports and the IOMMU dependencies. Only `mtk-vcu.ko` changes in the staged
files compared with TEST1. Fixing this dispatch mismatch does not establish
the cause of the black screen.

Under QEMU the separate guest build passed all twelve combinations of
AArch32/AArch64, both message sizes and three queues, including bad lengths,
bad IDs, zero padding, reply copyback and shutdown. QEMU lacks the MediaTek
IOMMU. The guest driver and test peer are excluded from the board package.
The full-load test uses the board driver without emulating a hardware codec.

## What goes into the test

`pair.py` checks both images, the 10,531 kernel exports against the BSP symbol
versions and namespaces, BTF, configuration and the original signed `zram.ko`.
The 186 modules used in recovery match the observed load order. TEST9 has them
in its recovery fragment. Neither the supplied boot ramdisk nor the platform
fragment alone carries the normal first-stage modules. Do not assume the
bootloader supplies the recovery fragment for normal Android boot.

`test9_stage.py` retires 64 redundant requests from the independent Android
plan and retains the existing four TEST9-only providers. It checks 19,533
symbol versions across the resulting 344 modules. The 158 late objects split
into 136 automatic, 8 requested by init and 14 optional modules.

| Original vendor_dlkm inventory | Count |
| --- | ---: |
| Already in TEST9 first stage | 38 |
| Mapped to the late test image | 150 |
| Built into the kernel (`lzo`, `lzo-rle`) | 2 |
| Held from automatic deployment | 7 |
| No implementation selected | 5 |
| Total | 202 |

Eight supporting objects bring the image to 158 modules. The held candidates
are `mtk-scp-audio`, `vcp`, `fair`, `fs3xxx_haptic`, `look_around`, `shrink_slabd`
and `trans_sched`. The remaining ports are `fpsgo`, `pnpmgr`, `tran_fre`,
`dev_gc` and `defrag_gc_ko`. The stock module set includes three 4.19 objects
(`read_ahead` and both GC drivers); the other 199 are from 5.10. The generic
MediaTek FPSGO core does not supply all the OEM callbacks. No stock UFS GC
commands are issued by these tests.

## Reproduce locally

Use a fresh output directory, the original matched artifacts, Android LLVM
and kernel tools, `pyelftools`, `lz4`, `cpio`, `dtc`, `veritysetup`, an ARM64
cross GCC, a static ARM64 BusyBox, QEMU virt and a built TF-A `PLAT=qemu`
tree with `fiptool`. `$D` is the absolute path to this directory, `$P` is a
new output path. `$VIRT` is a QEMU virt DTB with model `linux,dummy-virt`.
`$TEST1_IMAGE` is the reference TEST1 image identified above, used as a test
fixture for LAYAR2. Run the steps serially on a memory-constrained host.
No firmware, kernel binaries, phone logs or uploaded files belong in Git.

```sh
python3 "$D/pair.py" pair "$BOOT" "$TEST9" "$BSP" "$P" "$TOOLS/bin/avbtool"
python3 "$D/pair.py" firmware "$P" "$TFA"
python3 "$D/fixture.py" "$P/virt"
python3 "$D/build.py" "$GKI" "$P/bundle" "$P/local" --llvm "$LLVM/bin" \
    --tools "$TOOLS" --gendwarfksyms "$DWARF" --board
python3 "$D/pair.py" extend "$P" "$P/local" "$P/baseline"
python3 "$D/build.py" "$GKI" "$P/baseline" "$P/board-vcu" --llvm "$LLVM/bin" \
    --tools "$TOOLS" --gendwarfksyms "$DWARF" --vcu target
python3 "$D/pair.py" replace_vcu "$P/baseline" "$P/board-vcu" "$P/full"
python3 "$D/../stage-android.py" "$P/full" "$P/normal" --strip "$LLVM/bin/llvm-strip"
python3 "$D/test9_stage.py" "$TEST9" "$P/full" "$P/normal" "$P/stage"
python3 "$D/build.py" "$GKI" "$P/baseline" "$P/guest-vcu" --llvm "$LLVM/bin" \
    --tools "$TOOLS" --gendwarfksyms "$DWARF" --vcu guest
python3 "$D/vcu_guest.py" "$P" "$P/stage" "$P/guest-vcu" "$P/virt" \
    "$LLVM/bin" "$BUSYBOX" "$P/ipi.log"
python3 "$D/erofs.py" "$P/stage" "$P/payload.erofs" "$TOOLS/bin" "$P/Image" "$VIRT" "$BUSYBOX"
python3 "$D/wrap.py" "$P/payload.erofs" "$TOOLS" "$P/wrapped"
python3 "$D/load.py" "$P/stage" "$P/wrapped/vendor_dlkm.img" "$P/full" "$P/virt" \
    "$BUSYBOX" "$P/load.log" --firmware "$P/tfa.bin"
python3 "$D/package.py" assemble "$P/stage" "$P/wrapped" "$P/TEST2"
python3 "$D/phone_guest.py" "$BOOT" "$TEST9" "$P" "$P/stage" "$P/TEST2" \
    "$P/virt" "$BUSYBOX" "$P/phone.log"
python3 "$D/package.py" publish "$P/TEST2" "$P/phone.log" "$P/stage" "$P/load.log" "$P/X6833B-DLKM-TEST2-RAM.zip"
python3 "$D/screen.py" exercise "$BOOT" "$TEST9" "$P" "$P/stage" "$TEST1_IMAGE" \
    "$P/virt" "$BUSYBOX" "$TOOLS/bin" "$P/screen.log"
python3 "$D/screen.py" publish "$P/screen.log" "$P/X6833B-LAYAR2.zip"
```

For the separate display lab, `$STOCK_DRM` points to the original 5.10
`mediatek-drm.ko` from vendor_boot. Use the same TEST9 inputs as above:

```sh
python3 "$D/drm_lab.py" "$STOCK_DRM" "$P/stage/vendor_boot/lib/modules/mediatek-drm.ko"
for variant in base target guest; do
    python3 "$D/build.py" "$GKI" "$P/baseline" "$P/drm-$variant" --llvm "$LLVM/bin" \
        --tools "$TOOLS" --gendwarfksyms "$DWARF" --drm "$variant"
done
python3 "$D/drm_guest.py" "$P" "$P/baseline" "$P/drm-target" "$P/drm-guest" \
    "$P/virt" "$LLVM/bin" "$BUSYBOX" "$P/drm-ioctls.log"
python3 "$D/load.py" "$P/stage" "$P/wrapped/vendor_dlkm.img" "$P/full" "$P/virt" \
    "$BUSYBOX" "$P/drm-load.log" --firmware "$P/tfa.bin" --drm-trial "$P/drm-target"
cmp "$P/load.results.json" "$P/drm-load.results.json"
```

The packager pins the exact TEST2 image, module build IDs and the expected
Android `modprobe -D` output. A changed build needs review before release.
The full-load guest compares each result against `/proc/modules`. It loaded
186/186 early and 148/158 late modules. SCP returned `-ENODEV`, eight consumers
lost their providers and the LPM platform module failed with the virtual
firmware. TEST9 also logs ambiguous BTF debug types on five first-stage modules
and a missing extended version for `_gate_ic_backlight_set`. Leave these
phone-tested first-stage binaries unchanged for this comparison.

The separate recovery shell guest uses the real TEST9 mksh, toolbox, toybox
and awk, with fixture properties and RAM-backed block paths. The default
mode checks read-only mounting, file metadata, hashes and dependency order.
The two toolbox implementations returned identical `modprobe -D` output for
all 158 modules. The guest rejected an unknown implementation, a wrong slot,
a damaged archive and a changed manifest. It also checked that the mount was
removed and the live module set was unchanged at the end of the test.
The opt-in test uses only five pinned library objects without initialization
callbacks. It checks their live ELF build IDs and removes them in reverse
order. This test cannot demonstrate HAL, firmware or physical peripheral
compatibility. The 37,847,040-byte AVB envelope comes from the stock footer.
The installed partition size and ROM authorization are separate requirements
for deployment. `wrap.py` checks a local `NONE` footer, SHA-256 hashtree and
FEC; it does not sign the image for the device.
