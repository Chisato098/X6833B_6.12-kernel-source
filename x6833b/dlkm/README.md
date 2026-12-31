# X6833B Linux 6.12 vendor modules

## TEST24: Android brightness with TEST19 display policy

[TEST24 vendor_boot](https://gofile.io/d/Wz9Wgmgo), 67,108,864 bytes,
SHA-256 `d53effba439b6687b2b0259109c6685237f514e3c2a6b690d6b10d28e006454a`.
Use the **same** [TEST22 vendor_dlkm](https://gofile.io/d/z7llaKJd) as TEST23.
The TEST18 boot, stock V753 DTBO and OrangeFox prerequisites below apply.
This diagnostic build uses permissive SELinux and AVB `NONE`. Keep it off
the charger. If brightness or display regresses, restore the saved pair.
For comparison TEST23 has the previous DRM driver and identical gauge.

With permanent PQ relay and a legacy silky-brightness request, ARM32
reproduced PWM remaining at level 1638 when the LED HAL requested 824.
TEST24 keeps the LED driver in charge while the kernel's PQ relay bit is
set. Temporary PQ bypasses and atomic LEDs keep their existing behavior.
QEMU passed 76 virtual PWM samples with relay and 64 with PQ active,
including thermal limits, off/on, and ARM32/64 userspace. The KMS and
V753 EGL/gralloc model tests also passed. Physical luminance is unverified.

`relay_image.py TEST22 TEST23 "$BUNDLE" target24 "$LLVM/llvm-strip" "$TOOLS/bin/avbtool" TEST24`
uses `build.py --drm target`. Build `--drm replay` separately for QEMU only.
Three packages matched. Both Android loaders, both OrangeFox kernel
identities, CEK24 and the 20,220-import audit passed. Stock gaps remain
as listed under TEST22. The recovery scripts are unchanged from TEST22.

Run `sh /cek24` in the first OrangeFox terminal after Android. In Android,
use the same script (`TEST24/cek24.sh`) from a local shell or wireless ADB.
Record the brightness readings at two slider positions with automatic
brightness off. A `?` can mean a missing or unreadable attribute. Share
only the summaries. The gauge label `TEST23` and late label `TEST22` are
expected. The LED change attribute reports driver notifications; actual
panel brightness must be observed independently.

## TEST23: V753 fuel gauge

Use [TEST23 vendor_boot](https://gofile.io/d/V2zfH3cR) with the unchanged
[TEST22 vendor_dlkm](https://gofile.io/d/z7llaKJd), the TEST18 boot image
and original V753 DTBO. The 67,108,864-byte `vendor_boot` SHA-256 is
`cc46aa4d6e0d3ea1db011ac14ee5c5ae14ef2fa10715d8fc61289c185720ca70`.
Keep this trial offline and off the charger. Back up the current pair and
confirm the slot A recovery path before changing anything. Use the saved
pair for rollback; do not format data or metadata.

The V753 gauge library reports 118/17 commands and 776/39020-byte data
structures. The 6.12 drivers expect 125/22 and 952/55124. The X6833B build
selects the existing kernel algorithm for normal MT6358 boots and keeps it
active if a legacy version handshake arrives later. `supply_image.py`
changes only the two early battery modules and their recovery checksums.
It preserves TEST22's VBIF28 DT, JEITA, safety timer and charge limits.

QEMU used injected ADC, bias, battery presence and RTC values with the
board's own tables. The two saved levels (61 and 34), OCV fallback (53),
38.3 °C example and absent-battery case are simulated. A displayed level
or `Good` health alone cannot establish temperature accuracy, remaining
capacity or safe charging. Collect independent readings on the device.
Both Android loaders verified 356 build IDs and 43 BTF records. The audit
checked 20,220 versioned imports and found the same stock gaps as TEST22.

Build `--supply base`, `--supply target` and `--supply guest` with `build.py`.
The guest build is for QEMU only. With the TEST22 paths from the recipe below:

```sh
python3 "$D/supply_guest.py" "$PAIR" "$VIRT" TEST22/merged.dtb stage22 base23 target23 probe23 "$BUSYBOX" gauge.log
python3 "$D/supply_image.py" TEST22/vendor_boot.img stage22 target23 "$LLVM/llvm-strip" "$TOOLS/bin/avbtool" TEST23
```

## TEST22: OrangeFox, VBIF28, PN553 and module inventory

The phone booted Android with a working display on TEST19. TEST22 starts
from that exact vendor boot image. It leaves PQ in relay mode and keeps
the TEST19 panel, timings, modules and charging limits. TEST21's MMQoS
change is separate. **TEST22 is a diagnostic build. Do not test charging
until the temperature and capacity readings have been checked on hardware.**
Use only with backups, working rollback, the matching unlocked X6833B
slot A, the TEST18 kernel and the original V753 DTBO. Its AVB `NONE`
footers establish local integrity only. TEST18 runs SELinux permissively.

| Image | SHA-256 |
| --- | --- |
| [TEST22 vendor_boot, 67,108,864 bytes](https://gofile.io/d/l6A5bKp9) | `ffd0e3eb94f0cae532340b94c2bc75047ca4d86801770a12ccca08a97bc857de` |
| [TEST22 vendor_dlkm, 37,847,040 bytes](https://gofile.io/d/z7llaKJd) | `2018fc760d11e295962e6edb3931c223ff08cda9af796ed71f0cad9ba4cd7785` |

The recovery scripts now accept the exact TEST18 release and build ID in
addition to the original TEST9 pair. Slot, SD, module, mapping and version
checks still apply. A QEMU test of the scripts does not establish that the
phone's trusted services can decrypt data. Preserve userdata and metadata.
Restore the previous pair from the device backup if it fails.

`board_image.py` adds `regulator-always-on` to VBIF28 and enables the PN553
node before applying the ROM overlay. Both overlay tools agreed on the
changes. The QEMU regulator and I2C tests cover the software paths; measure
battery readings and test the NFC radio on the phone separately.

`resident.py` verifies 202 original objects, packages 200 modular providers
and eight helpers and leaves both LZO algorithms built into Linux. The 38
providers needed during early boot are byte-identical in both locations and
remain outside the automatic late list. Keep the 6.12 order: FPSGO now pulls
in CM, so replaying the 5.10 order makes Android skip two alias targets.
Both Android loaders in QEMU matched 356 live build IDs and resolved all
200 stock module requests. `stock_audit.py` checked 20,214 current imports;
of 1,919 original export names, 1,452 remain on the corresponding provider,
one moved, and 466 are absent across 40 modules. The old consumers of 236 of
those names are listed in the audit. This is incomplete OEM compatibility.
In particular, the ISP6S driver still selects a different sensor project.

Build the TEST20 codec pair and use `stock_stage.py` with the TEST22 image
as the first stage. Then, from the lab directory, with `$D` pointing here:

```sh
python3 "$D/board_image.py" "$TEST19" "$OVERLAY" "$TOOLS/bin" TEST22
# Run the normal stock_stage.py recipe here with TEST22/vendor_boot.img.
python3 "$D/resident.py" "$STOCK_MODULES" TEST22/vendor_boot.img base22 stage22
python3 "$D/erofs.py" stage22 all22.erofs "$TOOLS/bin" "$PAIR/Image" "$VIRT/lab.dtb" "$BUSYBOX"
python3 "$D/wrap.py" all22.erofs "$TOOLS" wrap22
python3 "$D/cek22.py" TEST22/vendor_boot.img cek22.sh
# After stock_guest.py runs on both resolvers, including --diagnostic:
python3 "$D/stock_audit.py" "$STOCK_MODULES" stage22 "$BUNDLE/vmlinux.symvers" toolbox.log ramdisk.log audit22
```

Run `adb shell sh -s < cek22.sh` on the host while Android is booted and
again at the first OrangeFox boot. The standalone report checks the current
power supply, mounts and device nodes. In recovery it also summarizes the
previous boot's pstore with fixed labels and counters. A `?` can mean the
caller could not read the field. Share the summary only. The script does
not mount a partition, enable charging or access private user files.

## TEST20 VCU trial

First collect the [TEST19 display result](#test19-display-overlay-trial)
with TEST16 late modules. For a separate codec test, keep TEST19 and change
only `vendor_dlkm_a` in fastbootd on a backed-up, unlocked X6833B with an
existing 37,847,040-byte mapping on slot A. Preserve all other partitions.
Stop if the slot, size, ROM or recovery path is uncertain.

| Image | SHA-256 |
| --- | --- |
| [TEST20 vendor_dlkm](https://gofile.io/d/QFtFme6h) | `6c6988da3a54fe32f97442885d9a1fa5e745011c68da7d3a2c3a091e108b8f18` |
| [TEST16 vendor_dlkm rollback](https://gofile.io/d/EnxmwL12) | `99bad41e7eada5903e3ca5b648c29dc32fb82851e8a912e78027f1d3121aebdc` |

Only `mtk-vcu.ko` changed. With TEST16, submitting a native `A100` request
after a 5.10 INIT reproduced a five-second timeout and daemon termination
on ARM32 and ARM64. TEST20 checks the negotiated ABI while publishing each
capability query. Eight mismatches returned `EAGAIN` before queueing, then
both clients completed their normal exchanges. V753 `v3avpud` passed two
starts and the AVC control test. This does not establish which protocol or
late image was on the phone. The original `/cek11` labels TEST20 as `lain`
if a suitable mapping exists. `?` means it could not check the image.

Repeat TEST19 staging with this revision's `--vcu target` and retain the
same `--codec target`. The stage digest is
`3f04e23c788710d1f590f7f6c1a9bd6b56e12e2870e535b1a67ff08a2afc8fe0`.
For `codec_guest.py --stale-control`, supply VCU guest and target builds
from `a69507619` with the new codec probe. Use current builds for the
[normal tests](#v753-codec-capability-tests). Two image builds matched,
including EROFS, local AVB `NONE`, verity and FEC. Parent vbmeta trust is
unknown. Both Android resolvers on TEST18 checked 356 ordered build IDs,
41 live BTF records, 46 aliases and eight PWM states. Keep TEST18 temporary.

## TEST19 display overlay trial

For the existing unlocked X6833B slot `_a` trial with working fastboot and
backups, change **only `vendor_boot_a`**. Keep the original `dtbo_a`,
`vbmeta`, slot, boot image and TEST16 late image. This is a diagnostic
experiment. It may change color accuracy. The TEST18 kernel remains
permissive; restore the original boot after temporary testing. The local
AVB `NONE` footer verifies the payload; parent vbmeta trust is unknown.

| Slot A image | SHA-256 |
| --- | --- |
| [TEST19 vendor_boot, 67,108,864 bytes](https://gofile.io/d/0scWt0wk) | `c1db6889af5ca6ab9d8f52edbe6d05398a84a47a668ee3ab3eed91db3e6bec92` |
| [TEST17 vendor_boot rollback](https://gofile.io/d/ScwCvPiV) | `74c72b344f077bcbf914a0c04af1a454d6ccf69a482dc8b3c87362eaa9b852e5` |
| [Keep TEST16 vendor_dlkm](https://gofile.io/d/EnxmwL12) | `99bad41e7eada5903e3ca5b648c29dc32fb82851e8a912e78027f1d3121aebdc` |

The supplied 8 MiB DTBO has a V753 fingerprint and one entry, index 0.
Recovery reports `ro.boot.dtbo_idx=0`. The stock display fragment resolves
to `/v908-legacy/legacy-dispsys_config` under a disabled parent. The active
6.12 path is `/soc/dispsys_config@14000000`. TEST19 applies a path overlay
at build time, switching `MTK_DRM_OPT_USE_PQ` from 1 to 0 in that node.
Its 50-element array retains all other values. Exactly one payload byte
differs from TEST17. The stock overlay preserves that change under both
`fdtoverlay` and `ufdt_apply_overlay`. Both ramdisks, GPIOs, PWM, clocks,
DSC, DSI timing, panel selection and module builds are unchanged. The
recovery script still identifies the DRM binary as TEST17.

Follow the [TEST16 procedure](#reproduce-test16) with `--orangefox --relay`
on `display_image.py` and use the resulting tree after applying stock entry
0 (SHA-256 `44837c5e8bc9fc757db9eeae36f36187b8a2fcdb8b92dbedf4a3b6da7f9ef3dd`).
The stage hash is `f3352d7c617a7113497eae7cb1e1972731639ac2bd1dda26ab3f4a70a3186393`.
Use this tree for `--picture`, `--display-options` and `--merged` in the
respective guests. The picture test uses the real options parser and checks
COLOR, CCORR, AAL, GAMMA and DITHER in RAM before and after the HAL releases
its own bypass. Both settings passed on ARM32 and ARM64, with 64 virtual
PWM measurements each. The V753 graphics guest presented six AFBC frames.
Both Android resolvers loaded 356 modules. OrangeFox loaded 186, verified
215 checksums and retained the three release guards. Physical scanout and
the installed phone's DTBO and vendor_dlkm hashes remain unconfirmed.

## TEST18 diagnostic boot

`6.12.121-android16-fontain-prjkt` keeps SELinux permissive on every boot
with this kernel. Use it only for temporary log collection. Restore the original
kernel afterward. Keep TEST17 `vendor_boot_a` and TEST16 `vendor_dlkm_a`
unchanged. Read the [rollback, logging and build instructions](DIAGNOSTIC-BOOT.md)
before use. The TEST17 OrangeFox data view requires the original kernel.

| Image | SHA-256 |
| --- | --- |
| [TEST18 boot, 67,108,864 bytes](https://gofile.io/d/yvsUb3Cc) | `9aa00d1ce3375e9da446f783f3834e66f7eeb1c94b0b7daf79e12a2b5d53f40c` |
| Original `boot_a` for rollback | `6dd012c5bab2d720396d93278cb63ffef2a9d050fe3e0b297245ba23ba66065b` |

The diagnostic boot uses a local development key. The unlocked phone's
bootloader may reject it. Prefer a one-time boot if supported.

The boot v4 ramdisk and command line match TEST9. The kernel's 10,531 exports,
CRCs, module certificate and base BTF match the original bundle. Android
Toybox in QEMU returned the exact release and `Permissive` after policy load
and `setenforce 1`. Both Android resolvers loaded 356 modules in order and
matched 41 live split BTF records. The V753 gralloc and composer test passed
six AFBC frames with simulated display hardware. The black screen remains under
investigation. This build does not start ADB or automatically collect logs.

## TEST17 display trial

On a matching unlocked X6833B with confirmed slot `_a`, working recovery
and backups, replace **only `vendor_boot_a`** if TEST16 is already installed.
Keep `boot_a`, the active slot, vbmeta, partition sizes and data unchanged.
Check SHA-256 before flashing. The AVB `NONE` footer was verified locally;
the ROM's parent vbmeta has not authorized these trial images.

| Partition | Raw image | SHA-256 |
| --- | --- | --- |
| `vendor_boot_a` | [TEST17](https://gofile.io/d/ScwCvPiV), 67,108,864 bytes | `74c72b344f077bcbf914a0c04af1a454d6ccf69a482dc8b3c87362eaa9b852e5` |
| `vendor_dlkm_a` | [keep TEST16](https://gofile.io/d/EnxmwL12), 37,847,040 bytes | `99bad41e7eada5903e3ca5b648c29dc32fb82851e8a912e78027f1d3121aebdc` |
| `boot_a` | keep existing kernel | `6dd012c5bab2d720396d93278cb63ffef2a9d050fe3e0b297245ba23ba66065b` |

The previous phone log shows boot completion with six compressed OVL
samples and increasing RDMA0 EOF counts. The screen stayed black throughout.
The log did not record vertical stride. In QEMU, forwarding a zero stride
from gralloc to `DrmDevice` placed the AFBC body at the header in all four
frames. TEST17 reconstructs missing rows for the exact 10,891,264-byte
nonsecure full-screen RGBA/RGBX import. A supplied height is preserved.
The composer can also substitute the visible height itself, so this test
does not establish that the phone needs the correction.

On the first return to OrangeFox, run `sh /cek11` in Terminal and photograph
the report. `VPITCH nol/pulih/valid` counts sampled compressed layers with
zero input, corrected zero input and supplied heights of 2460 or 2464.
`vendor_dlkm_a=TEST16` confirms the matched partition; `?` means the
existing mapping could not be checked. The report reads locally without
mounting partitions. The [TEST15 notes](#test15-display-trial) include the
last pair that showed an animation. Restoring [TEST15](https://gofile.io/d/BBwJIjrz)
alone reverts this trial and retains the previously reported black screen.

Reproduce using the [TEST16 procedure](#reproduce-test16) with the TEST17
DRM target. Two builds matched byte for byte. Only `mediatek-drm.ko`,
`e3-stage.sha256` and `cek11` changed relative to TEST15. The DRM build ID
is `cecb709145b9044d953c126b8097c92df3722ae6` and `stages.json` SHA-256 is
`708929d3961131f8b6083fad88442b0e56f84b0a7d4068efb8ae63023f9b3987`.
Both Android resolvers loaded all 356 modules with matching build IDs and
41 live split BTF records. The QEMU tests cannot verify panel output.

## TEST16 codec trial

Use the matching X6833B ROM and the existing verified `boot_a` on an
unlocked phone with slot `_a` confirmed, working recovery and backups. If
TEST15 is already installed, replace **only `vendor_dlkm_a`**. Keep the
partition sizes, slot, data and vbmeta unchanged. Verify SHA-256 first.

| Partition | Raw image | SHA-256 |
| --- | --- | --- |
| `vendor_dlkm_a` | [TEST16](https://gofile.io/d/EnxmwL12), 37,847,040 bytes | `99bad41e7eada5903e3ca5b648c29dc32fb82851e8a912e78027f1d3121aebdc` |
| `vendor_boot_a` | [TEST15](https://gofile.io/d/BBwJIjrz), 67,108,864 bytes | `9f3867ff127d5f1a1418fb415c42d56ccadbe71b0346937d835e448392e487a8` |
| `boot_a` | keep existing kernel | `6dd012c5bab2d720396d93278cb63ffef2a9d050fe3e0b297245ba23ba66065b` |

Only `mtk-vcu.ko`, `mtk-vcodec-dec.ko` and `mtk-vcodec-enc.ko` changed in
the late filesystem. The original V753 daemon answered decoder and encoder
capability queries on two successive starts in each guest. See the
[codec tests](#v753-codec-capability-tests) for limits. Playback, recording,
boot animation and the Android screen still need a phone test.

On the first return to OrangeFox after a black screen, run `sh /cek11`
in Terminal and photograph the output before rebooting. TEST15's script
predates this image: `vendor_dlkm_a=lain` is expected when it can read
TEST16, and `?` means the mapping was unavailable. Neither verifies the
image. To undo only TEST16, restore [TEST14 vendor_dlkm](https://gofile.io/d/SgMQPjIJ).
The [TEST15 notes](#test15-display-trial) include the last pair confirmed
to show an animation and the limits of that rollback.

### Reproduce TEST16

Build both `target` outputs using the [codec instructions](#v753-codec-capability-tests).
Repeat the [display pair commands](#reproducing-the-display-pair) in fresh
directories, adding `--video "$OUT/vcu-target" "$OUT/codec-target"` to
`stock_stage.py`. Both independent runs produced identical raw images.
`stages.json` SHA-256: `87d5faaf038408a4a43f2ffe083f1e916bb83fde13ef08c261a68f3ce6efccc7`.
The 13,365,248-byte EROFS contains 170 modules and four metadata files.
The local AVB `NONE` footer, hash tree and FEC were checked. The ROM's
parent vbmeta has not authorized this trial image.

The two Android resolvers each loaded 356 modules in order, with 356
matching build IDs and 41 live split BTF records. The pair covers 202
stock requests, 46 aliases and 20,214 symbol versions. Each staging also
passed the DMA-BUF, PRIME and fence tests with zero, native and legacy
SSPM properties. See [current inventory](../ANDROID-BRINGUP.md#current-inventory).

## TEST15 display trial

Use only on the matching X6833B ROM, with an unlocked bootloader, confirmed
slot `_a`, and a working recovery and rollback path. Keep `boot.img` and
the current slot. The new file is the first row. Leave `vendor_dlkm_a`
alone if it already matches the second row. Do not wipe data, resize logical
partitions or change vbmeta. The AVB `NONE` footers provide local integrity
checks; a locked device needs authorization by its parent vbmeta.

| Partition | Raw image | SHA-256 |
| --- | --- | --- |
| `vendor_boot_a` | [TEST15](https://gofile.io/d/BBwJIjrz), 67,108,864 bytes | `9f3867ff127d5f1a1418fb415c42d56ccadbe71b0346937d835e448392e487a8` |
| `vendor_dlkm_a` | [TEST14](https://gofile.io/d/SgMQPjIJ), 37,847,040 bytes | `ebdbb08d5361d8a0550957ae35ff82f52b36f1c3b71f26333a6ecd959c1d616e` |
| `boot_a` | keep existing kernel | `6dd012c5bab2d720396d93278cb63ffef2a9d050fe3e0b297245ba23ba66065b` |

The two independent builds are byte-identical. Relative to TEST14 the
recovery archive changes only `lib/modules/mediatek-drm.ko`, `e3-stage.sha256`
and `cek11`. The device tree, panel, PWM, LED, SSPM, Mali and EROFS image are
unchanged. The DRM build ID is `729ee261a9bc364dd8ec647ff666bc4e0f076743`.
The module restores `SKIP_CONFIG`, retains the color transform blob through
the atomic state lifetime and preserves the single linear CCORR configuration
when HiOS supplies a non-linear matrix. The codec trials are separate.

The V753 Android `libdrm.so` client found all 23 expected CRTC properties
in QEMU, compared to 22 on TEST14. It also exercised three modes, 15 planes,
the dim layer, blank and resume. Both OrangeFox runs checked 215 checksums,
186 early modules, live DRM/BTF, eight PWM states and read-only mapping
checks. These tests cannot confirm physical scanout or the lock screen.

If Android goes dark, try one sleep/wake cycle. On the **first** return to
OrangeFox open Terminal and run `sh /cek11` before rebooting again. A photo
of the report is enough. It counts sampled OVL configurations, RDMA0 EOF
progress, boot animation events and VCU timeouts without reading pixels or
uploading data. An absent event may have rolled out of pstore. No ADB is
needed. The last pair that showed an animation was [TEST10 vendor_boot](https://gofile.io/d/p6uqmG7G)
with [TEST2 vendor_dlkm](https://gofile.io/d/8NfbkAXk); the display still
went black afterwards. Their hashes are in the historical table below.

### Reproducing the display pair

Use the pinned TEST11 base, stock overlay, paired BSP and tools described
below. Supply the production outputs for DRM, LED, board, performance,
storage, SSPM and Mali. Use new output directories for each build.

```sh
python3 "$D/display_image.py" "$TEST11" "$BUNDLE" "$DRM" "$LED" "$STOCK_DTBO_0" \
    "$LLVM/bin/llvm-strip" "$TOOLS/bin/avbtool" "$OUT/fox" --orangefox
python3 "$D/stock_stage.py" "$TEST2_STAGE" "$OUT/fox/vendor_boot.img" "$BUNDLE" \
    "$BOARD" "$PERF" "$GC" "$OUT/stage" --strip "$LLVM/bin/llvm-strip" --gpu "$SSPM" "$MALI"
python3 "$D/erofs.py" "$OUT/stage" "$OUT/stage.erofs" "$TOOLS/bin" "$P/Image" "$P/virt/lab.dtb" "$BUSYBOX"
python3 "$D/wrap.py" "$OUT/stage.erofs" "$TOOLS" "$OUT/wrapped"
```

`stages.json` SHA-256: `8881cc754a036cb40aa1eb7e51d64bf7ac04a77f66eaba874f9a0fab829ee512`.
The late image has 170 modules and four metadata files. The paired inventory
covers 202 requests, 46 aliases and 20,211 symbol versions. Both `toolbox`
and `toolbox_ramdisk` loaded all 356 modules in the expected order, with
356 matching build IDs and 39 matching live split BTF records. See the
[current inventory](../ANDROID-BRINGUP.md#current-inventory) for the split.

### V753 composer on the RAM display

```sh
python3 "$D/hwc_guest.py" "$P" "$BUNDLE" "$DRM" "$REPLAY" "$P/virt" \
    "$OUT/fox/vendor_boot.img" "$MERGED" "$NDK" "$ROM" "$RUNTIME" "$VNDK31" \
    "$BUSYBOX" "$OUT/hwc.log"
```

Use the production `--drm target` and test `--drm replay` build directories,
the merged TEST15 DT and the Android inputs below. The 80 pinned files include
the V753 `hwcomposer.mtk_common.so` and `libdrm.so`. The client uses the
composer's own `DrmDevice` singleton. `checkProperty()` returned `-EINVAL`
on the TEST14 control (missing `SKIP_CONFIG`) and zero on TEST15. For the
`--baseline` control use TEST14's `vendor_boot` and target, replay that
target with `replay_crtc.c` from `c37d8601a` and keep the updated RAM PQ
capability callback. Both versions discovered 15 planes, 120/90/60 Hz,
the dim framebuffer and a linear 13-bit CCORR with identity 2048.

The client creates a primary session, calls `blankDisplay` off and on, and
destroys the session. The supervisor then sends SIGTERM and unloads the
test DRM module. The expected two disables include final cleanup. There
must be no pending fences or remaining buffers. In a separate experiment,
returning from `main` aborted in `HWCMediator::~HWCMediator` during process
exit on **both** versions. The supervised run does not exercise that
destructor. This guest lacks Android's service manager and `cust_pq.xml`;
it tests the DRM interface, not a full SurfaceFlinger session.

### Mali userspace on the G57 model

To run the V753 EGL libraries, append `--egl "$NDK" "$ROM" "$RUNTIME" "$VNDK31"`
to a `gpu_guest.py` run with `--display`, `--model`, `--stage`, `--merged` and
`--llvm`. Use the Linux x86_64 LLVM prebuilt root from NDK r26 and the extracted
ROM and APEX trees below. The test pins 66 ELF inputs for each ABI. The linker
keeps system `libbinder_ndk` and its system C++ Binder dependencies separate
from VNDK 31. No Android binaries are included in the lab source or images.

Both ARM64 and ARM32 reported EGL 1.4, 25 configs and Mali-G57 MC4 GLES 3.2
with the r32p1 driver. Each compiled two shaders, drew and swapped twice on a
32×32 pbuffer, destroyed the context and returned to the original DMA-BUF
count. The JM model acknowledges work without executing shader instructions.
This checks submission and API compatibility; it cannot validate pixel values.

Append `--gralloc` to the above EGL run to include the two V753
`vendor/lib{,64}/hw/mt6789/gralloc.common.so` files and the 64-bit composer.
The system GLES dependency uses the system copies of `libEGL` and
`libunwindstack`. The combined runtime uses 99 ARM32 and 125 ARM64 files.
The guest checks four producer/consumer combinations per ABI and repeats
the ARM64 cases through `DrmDevice::createFbId`. All 12 allocations used
`mtk_mm-uncached` and a GED `gralloc_extra` descriptor. GETFB2 reported
1080×2460 ABGR8888, 1088 pixels per row (4352 bytes), and the expected
linear or premultiplied modifier. The test verifies removal, descriptor
closure and baseline DMA-BUF totals. `FbCacheInfo::paramIsSame` rejected
changes to size, stride, format or protection, but accepted a blend-only
change. This tests the comparison and fresh framebuffer creation separately.

With TEST17 and a fresh replay build, `--gralloc` also runs the OVL connect,
config and start callbacks on both RAM register banks. The client verifies
the ROI and relay control, OVL0's background input from OVL0_2L and the
per-layer compression and enable bits. It alternates two pairs of gralloc
buffers over six `DrmDevice` commits. The first four combine a wide AFBC
background with a linear premultiplied foreground. The last two keep only
the opaque 1080×2460 AFBC layer, with plane alpha disabled.

The ordinary AFBC stride and row fields are both zero. The allocated plane
is 1088×2464. The first pair uses zero rows from `gralloc_extra_query`, the
next uses 2464 and the last uses 2460 from V753 `HWCBuffer::setupPrivateHandle`.
That last path substitutes the visible height for zero in this guest. The
client supplies byte pitch from plane 0 and sets compression explicitly.
The phone's framework and allocator may supply different metadata.
The real composer queries HRT, prepares input and present fences, updates
the overlays and triggers the atomic commit. The guest checks both Mali
and display attachments, the 164 KiB header offset, tile pitch, clipping,
six present signals, ten release signals and six Mali waits. Only the
QEMU driver exposes the RAM register reader. Physical rendering, the
framework's choice of formats and actual panel output need a phone test.

## V753 codec capability tests

These builds are separate from the TEST15 display pair. The 5.10 V753
daemon uses different capability messages and table strides. The unmodified
6.12 driver sent `0xa100` and timed out in QEMU, matching the decoder error
in the Android console. The control build uses the original files at
`c0304606b4e581f0ce8849281ff48befc9f38008`; retain that commit locally.
Use the full TEST2 bundle (including the 128-import VCU) for these commands.

```sh
for kind in vcu codec; do
    for mode in base guest-base target guest; do
        python3 "$D/build.py" "$GKI" "$BUNDLE" "$OUT/$kind-$mode" --llvm "$LLVM/bin" \
            --tools "$TOOLS" --gendwarfksyms "$DWARF" "--$kind" "$mode"
    done
done
run_codec() {
    python3 "$D/codec_guest.py" "$P" "$OUT/stage" "$BUNDLE" "$OUT/codec-$1" \
        "$OUT/codec-$2" "$OUT/vcu-$2" "$P/virt" "$LLVM/bin" "$BUSYBOX" "$OUT/$3.log" \
        --transport-target "$OUT/vcu-$1" "${@:4}"
}
run_codec base guest-base control --baseline
run_codec target guest ipi
run_codec target guest service --service "$ROM" "$RUNTIME" "$VNDK31"
python3 "$D/build.py" "$GKI" "$BUNDLE" "$OUT/vcu-guest-life" --llvm "$LLVM/bin" \
    --tools "$TOOLS" --gendwarfksyms "$DWARF" --vcu guest-life
python3 "$D/codec_guest.py" "$P" "$OUT/stage" "$BUNDLE" "$OUT/codec-target" \
    "$OUT/codec-guest" "$OUT/vcu-guest-life" "$P/virt" "$LLVM/bin" "$BUSYBOX" \
    "$OUT/lifecycle.log" --transport-target "$OUT/vcu-target" --lifecycle \
    --service "$ROM" "$RUNTIME" "$VNDK31"
```

Run in Bash. `$ROM` is the extracted X6833B V908 dump with V753 vendor
files, including `vendor/bin/mt6789/v3avpud.mt6789`, `vendor/lib` and
`system/system/lib`. `$RUNTIME` and `$VNDK31` are the extracted filesystem
roots of `com.android.runtime.apex` and `com.android.vndk.v31.apex` from
that build. The test checks the complete 37-file set, runs the ARM32
daemon twice and checks 28 decoder formats, 19 encoder formats, 8 and 2
frame-size entries, raw formats and AVC. The separate 32/64-bit clients
exercise bad lengths, incorrect contexts and short mappings. The QEMU
probe uses the same device context callbacks as the production codecs.
It waits for both the shared-memory mapping and the daemon's INIT message,
then checks that the protocol resets when each process exits. The guest
temporarily bind-mounts the MT6789 model string over the userspace model
file for the chip reader. The kernel's device tree retains its virt model.
The optional `guest-life` helper also runs AVC control requests through
the same daemon. Two cycles produced twelve acknowledgements and fourteen
codec-selection callbacks, released ten scratch pages and left no open
handles. Register mappings use private RAM on QEMU virt. Never stage this
helper on a phone. The tests do not exercise actual bitstreams, codec IRQs
or IOMMU mappings on the phone.

## Historical TEST11 display trial with vendor_dlkm TEST2

Target: `6.12.121-android16-7-4k-x6833b-bsp`, build ID
`79ccd7a1bd7024a859a16a5a68693f6c9b298723`, slot `_a` only. TEST11 is an
experimental `vendor_boot.img` for the existing TEST9 boot image, ROM and
`vendor_dlkm.img` TEST2. The footer uses AVB `NONE`, as in TEST9. Local
integrity checks do not authorize the image on a locked device. The phone
tester saw Android's boot animation on TEST10, followed by a black screen.
Boot completion, the lock screen, sleep/wake and recovery in this build
remain unconfirmed. Keep a working TEST9 backup and access to fastboot.
Do not switch slots or wipe data.

| Artifact | SHA-256 |
| --- | --- |
| Existing `boot.img` | `6dd012c5bab2d720396d93278cb63ffef2a9d050fe3e0b297245ba23ba66065b` |
| Original OrangeFox TEST9 `vendor_boot.img` | `e431b3cdcef11b0bf2ca5ffd4a8811f368768e58456aa923f437bb449c1e421d` |
| [TEST10 `vendor_boot.img`](https://gofile.io/d/p6uqmG7G) (67,108,864 bytes) | `58f5b0122e2145dac403e7249e383d686aa3bfd6fe3e3cba4520363f86256b3e` |
| [TEST11 `vendor_boot.img`](https://gofile.io/d/1QopYp28) (67,108,864 bytes) | `5bf4600d49fe3277a921e92432b5ebf0dee108077036b37c1f5ef776ce3a5960` |
| TEST10 `lib/modules/mediatek-drm.ko` | `85e29cc0a61c3af264bef3bc547a87d417de221c90c759f40680f335e741b5d3` |
| [Existing TEST2 `vendor_dlkm.img`](https://gofile.io/d/8NfbkAXk) | `784a179826bbbc0e11e5f71d221f1f307a41d1c0ceb31d0eca1418af43aea3cf` |

TEST11 restores the V908 `/soc/mtk_leds` path and its DT symbol. Applying the
stock overlay changes only the same two characters in the merged tree. A
reference V898 policy labels the resulting `brightness` path for the light
HAL. The policy on the installed ROM and the cause of the black screen are
still unknown. All 4,257 original TEST10 recovery entries, including 208
modules and the load lists, are byte-identical. The sole addition is `/cek11`.

To isolate this change, keep TEST2 and the existing boot image. Only replace
`vendor_boot_a` after confirming slot A and a working recovery path. Keep the
previous vendor_boot for rollback. If the screen goes dark, check for a faint
image under a flashlight, and try one power-button sleep/wake cycle. In the
TEST11 OrangeFox terminal, `sh /cek11` prints a short Indonesian report. It
does not mount, save or upload anything. Missing previous logs and unmounted
partitions are allowed; the recovery brightness belongs to the current boot.
Dropbox and tombstone ages may refer to older boots.

The diskless TEST11 run exercised both Android module resolvers, all 215
checksums and all 186 early loads. With the merged LED node, RAM registers
and 65 MHz fixed clocks, eight brightness requests including off, minimum
and maximum gave identical PWM states on TEST10 and TEST11. The guest also
checked `/cek11` using OrangeFox binaries with missing and synthetic records.
The two-stage results below were unchanged. QEMU has no physical panel.

TEST10 keeps both module paths, the platform fragment, DTB, fstab, recovery
programs, load order and 207 other modules. Of 4,257 recovery entries, only
`lib/modules/mediatek-drm.ko` and its line in `e3-stage.sha256` change. The
original `ramdisk-files.sha256sum` is a historical 5.10 inventory. OrangeFox
checks `e3-stage.sha256`. The DRM module is in the recovery fragment shared
with the phone's recovery environment. Reverting `vendor_boot` to TEST9
restores its original driver. The normal bootloader fragment selection and
the installed Android userspace ABI still need confirmation on the device.

In QEMU, the two Android `modprobe` builds returned the expected DRM paths.
The extracted TEST10 stage passed all 215 checksums. All 186 early modules
loaded; the live DRM build ID was `f9ed752c185ceffcce2b2c34841df1a0ec6375bf`
and the runtime BTF matched the packaged object. Checking versions with
TEST2 covered 19,534 imports across 344 modules. The full simulation loaded
148 of 158 late modules with the same ten failures as the TEST9 baseline.

## Earlier diagnostics for the original TEST9 only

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

## Display trial and evidence

The later phone console covers 245.36–270.18 seconds. Five sequences show a
single direct-link layer on display 0, `gles invalid, disp:3, head:0, tail:0`,
`check_disp_info fail`, and `layering_rule_start error:-14`. Init reports
signal 11 from `vendor.hwcomposer-2-3` about 167–175 ms later each time, then
stops SurfaceFlinger and zygote. The VCU messages reported below are absent
in this excerpt. The log does not identify the exact ioctl size or contain a
composer backtrace. The order of the errors alone cannot prove causality.

The 5.10 rule checks the GLES upper bound only for nonempty displays. The
legacy path now accepts both `(0,0)` and `(-1,-1)` for a zero layer count.
It supplies `(-1,-1)` internally and preserves the caller's empty slots and
pointers on return. Active `(0,0)` still means layer zero. The unmodified
6.12 check remains in effect for native requests. On the first successful
conversion, look for `[DISP] X6833B HRT: legacy bytes=...` in the kernel log.
An unexpected request or a failed conversion gets a rate-limited diagnostic.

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

The isolated Kbuild selects the DDK panel flags from `mediatek-bazel_defconfig`
to preserve the `0x3700` DSI read packet. It compares the machine code for
DSI reads, driver binding, init and cleanup with the BSP and checks both
ioctl pointers in `mtk_drm_fops`. The existing X6833B panel module is kept.

Two QEMU fixtures use ARM32 and ARM64 clients. The first runs ten guarded
tests including permissions, invalid ranges, the phone's empty slot, panels
and copyback. The second runs the MT6789 layering rules on a software CRTC
with 32 TEST9 providers, synthetic resizer limits and fallback bandwidth
bounds. The strict BSP path reproduces the rejection once per architecture.
Twenty-four legacy/native pairs agree on layer results, weights and sequential
frame indices for 1–20 layers; all 48 frames' property blobs are released.
The replay compares the NT36672E timing tables with `panel-x6833b.ko`, tests
all nine 120/90/60 Hz mode decisions and checks the compiled `.text` of the
converter, DSI, both layering objects and MT6789 platform against the board build. Both fixture modules
are excluded from the device images. Hardware scanout and MMQOS remain untested.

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

## Historical TEST2 inventory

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
    --tools "$TOOLS" --gendwarfksyms "$DWARF" --vcu base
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

For the separate display build, `$STOCK_DRM` points to the original 5.10
`mediatek-drm.ko` from vendor_boot. Use the same TEST9 inputs as above:

```sh
python3 "$D/drm_lab.py" "$STOCK_DRM" "$P/stage/vendor_boot/lib/modules/mediatek-drm.ko"
for variant in base target guest replay; do
    python3 "$D/build.py" "$GKI" "$P/baseline" "$P/drm-$variant" --llvm "$LLVM/bin" \
        --tools "$TOOLS" --gendwarfksyms "$DWARF" --drm "$variant"
done
python3 "$D/drm_guest.py" "$P" "$P/baseline" "$P/drm-target" "$P/drm-guest" \
    "$P/virt" "$LLVM/bin" "$BUSYBOX" "$P/drm-ioctls.log"
python3 "$D/drm_guest.py" "$P" "$P/baseline" "$P/drm-target" "$P/drm-replay" \
    "$P/virt" "$LLVM/bin" "$BUSYBOX" "$P/drm-hrt.log" --replay "$P/stage"
python3 "$D/drm_image.py" "$TEST9" "$P/full" "$P/drm-target" "$LLVM/bin/llvm-strip" \
    "$TOOLS/bin/avbtool" "$P/TEST10"
python3 "$D/drm_boot.py" "$BOOT" "$TEST9" "$P/TEST10" "$P" "$P/stage" "$P/full" \
    "$P/virt" "$BUSYBOX" "$P/drm-boot.log"
python3 "$D/load.py" "$P/stage" "$P/wrapped/vendor_dlkm.img" "$P/full" "$P/virt" \
    "$BUSYBOX" "$P/drm-load.log" --firmware "$P/tfa.bin" --drm-trial "$P/TEST10"
cmp "$P/load.results.json" "$P/drm-load.results.json"
python3 "$D/backlight.py" "$P/TEST10/vendor_boot.img" "$STOCK_DTBO_0" \
    "$TOOLS/bin/avbtool" "$P/TEST11"
python3 "$D/drm_boot.py" "$BOOT" "$TEST9" "$P/TEST10" "$P" "$P/stage" "$P/full" \
    "$P/virt" "$BUSYBOX" "$P/boot11.log" --test11 "$P/TEST11/vendor_boot.img" "$STOCK_DTBO_0"
```

`$STOCK_DTBO_0` is the raw V908 overlay, SHA-256
`d31db27f1dd174a39f728951bd7777658fc598f4b60275592196598fb98c63c3`.
The TEST11 builder requires the exact published TEST10 input. Repeated builds
used LZ4 1.9.3 and DTC 1.6.1 with Android avbtool 1.3.0.

`drm_image.py` emits a new `TEST10` directory with the raw image, the
stripped module for the two-stage load test and local metadata. It never
writes a partition. `drm_boot.py` reopens the image, checks the exact boot
pair and TEST2 module inventory, and exercises the early load list on virt.
Build IDs and hashes can depend on the build directory and toolchain; the
table above identifies the tested files. A new build requires fresh checks.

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
