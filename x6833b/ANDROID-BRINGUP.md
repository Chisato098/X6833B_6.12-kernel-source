# X6833B Android module bring-up

## Scope and limits

This work adapts source to Linux 6.12; it does not make 5.10 `.ko` files load by
editing their version strings, CRCs, signatures or binary metadata. Keep the
matching Image, module certificate, configuration and providers together.
Kleaf KMI checks, module signature protection, OEM authentication, ROM identity
checks and storage verification stay enabled.

**Device evidence:** the TEST10/TEST2 pair displayed the Android boot
animation, followed by a black screen. The animation disappeared on TEST14.
The TEST16 phone report describes a black screen even during the animation.
The previous-boot console covers seconds 19.65–36.07 and shows `bootanim`
exiting, `sys.boot_completed=1`, six opaque 1080 × 2460 AFBC samples and
RDMA0 EOF advancing from 2236 to 3649. Two decoder capability timeouts
and daemon restarts remain. The excerpt lacks early initialization, the
active vendor_dlkm hash and AFBC row counts. Visible pixels cannot be
inferred from EOF or boot completion.

[TEST15](dlkm/README.md#test15-display-trial) isolates the DRM changes from
codec work. [TEST16](dlkm/README.md#test16-codec-trial) keeps TEST15's
`vendor_boot` and changes three late modules to support V753 codec discovery.
[TEST17](dlkm/README.md#test17-display-trial) keeps the TEST16 late image,
handles a zero vertical stride on one verified AFBC layout and adds row
counts and TEST16 recognition to the read-only OrangeFox report.
The TEST18 log still shows a black screen with permissive SELinux, five
samples of `rows=2464/2464` and RDMA0 EOF rising from 4708 to 5284. The
previous Android log begins at 67.27 seconds. It includes three A100
decoder timeouts. The DSI PCW message at 1120 Mbps comes from the driver's
integer-MHz fallback. [TEST19](dlkm/README.md#test19-display-overlay-trial)
isolates the active display's picture-quality bypass using a path overlay.

QEMU exercises module loading, shared buffers and display state
transitions. The real panel, Mali rendering, HiOS lock screen, Trustonic,
SCP/ADSP firmware and camera still require device validation. Keep the offline
build products separate from the paired raw trial images.

OrangeFox E2 is a separate known-working baseline. Its input `boot.img` and
recovery fragment are not changed by the Android staging or filesystem tools.
The E2 image SHA-256 remains
`8cdfc76453fa739d43d8a6b52b13aea7acb58d313941f46f8ad89f73ae5adeaf`.

## Current inventory

`dlkm/stock_stage.py` checks all 202 stock requests against the 6.12
providers. Of these, 38 resolve in `vendor_boot`, 138 in the automatic late
list, 10 via distinct init requests and 14 via optional modules. `lzo` and
`lzo-rle` are built in. Eight helpers bring the automatic late list to 146.
There are 186 early and 170 late modules. Two init repeats are checked
separately. Provider selection and loading do not prove identical OEM
behaviour on the phone. The older inventories below refer to earlier builds.

## Earlier inventory, providers and load stages

`stock/vendor_dlkm.load` has 178 entries. Twelve vendor `.rc` insmod requests,
including two repeats from the main list, and 14 optional modules account for
all 202 stock vendor module files. The lists contain names only, not binaries.
The public X6833B V898 startup reference is XOS 14, **not** the installed
HiOS 16.3 vendor image.

`verify-candidates.py` validates both separate stages and their union. Legacy
MT6789 SWPM, LPM, CM, GPufreq and MCUPM v2 are selected explicitly. CMDQ, ADSP
and CCCI share one DEVAPC provider; do not combine the two DEVAPC implementations.
`system_heap.ko` supplies `system`, `system-uncached`, `mtk_mm` and
`mtk_mm-uncached` in place of `mtk_mm_heap.ko`.

`stage-android.py` puts the UFS, display, USB, gauge and CPU-frequency provider
closure in the normal-boot ramdisk and defers later modules to vendor_dlkm.
Hard/pre dependencies precede their consumers. Android reverses dependency
tokens, so the emitted `modules.dep` reverses each direct dependency list.
References to first-stage-only paths are retired after SwitchRoot and recorded
in the manifest instead. Eight available connectivity modules retain their
exact `.rc` insmod filenames and remain out of the automatic list. MET and
read-ahead remain optional. Unvalidated charger/bring-up/debug alternatives
stay in `HOLD`, not in automatic load lists.

```sh
python3 x6833b/verify-candidates.py /path/to/bsp /path/to/new-report.json
python3 x6833b/stage-android.py /path/to/bsp /path/to/new-stage
python3 x6833b/make-dlkm.py /path/to/new-stage /path/to/new-vendor_dlkm.ext4 \
    --tools /path/to/prebuilts/kernel-build-tools/linux-x86/bin
```

Staging requires `llvm-strip`, pyelftools, binutils and OpenSSL. Signed GKI
modules are copied intact; only unsigned modules have debug information
stripped. Imports, dependencies, aliases and signatures are checked again.

The ext4 builder uses 4096-byte blocks, no journal, root ownership, mode 0755
for directories and 0644 for files, and `u:object_r:vendor_file:s0` labels.
Only manifest-covered module files and four text metadata files may enter the
image. It verifies every inode's ownership/mode/label and extracted file hash
with `debugfs`, plus `e2fsck -fn`. UUID, directory hash seed and timestamps are
deterministic. **Its calculated size is a guest filesystem capacity, not the
phone's logical partition size.** No phone AVB footer/chain is generated.

## Verified runtime tests

The final complete **v3b** build contains 776 modules. Its matching Image SHA-256
is `29933aa28f70b02f7f925c7df77f962c02491df83d95137ebc3d2dd93590f089`.
The combined candidate closure has 353 modules and 19,827 matching symbol
versions. Staging produces 340 modules: 118 early, 200 late automatic, eight
RC-only and 14 optional, with 19,222 matching symbol versions after stripping.
Of the complete 202-file stock vendor inventory, 186 have concrete candidates,
two are built-in and 14 remain unresolved. Twelve unresolved entries are in
the main list. This includes unported OEM performance policies and haptics;
matching the remaining module names is not a claim of complete hardware support.

### Remaining stock ports and the incremental audio candidate

The published v3b counts above are unchanged by the following source work.
`audio_scp:mtk-scp-audio` now has a separate DDK target, but it is deliberately
in `stage-android.py`'s `HOLD` set. Do not count a source target as a built or
validated hardware port. The earlier PCM code accepted an `iov_iter` in its
ASoC callback but passed it to helpers expecting raw userspace pointers.
`scp_audio_iter.h` uses the real 6.12 iterator API in both directions, handles
ring wrap, rewinds the iterator on partial faults, and commits ring indices
only after successful copying. Its standalone QEMU test passed 23,325 cases
on each of three insertions using the final v3b Image (69,975 cases total),
including genuine faults across an unmapped user page. This does **not** test
the complete PCM driver, SCP firmware, shared-memory lifetime or physical audio.

The first incremental DDK build of the audio target succeeded: all 17 stock
export names, both stock DT aliases and 1,133 imported-symbol CRCs across its
20-module dependency closure match the final v3b baseline. Later probe/genpool
error-unwind changes are a development checkpoint, not a validated release.
The target remains outside the board's automatic build and deployment lists.

`drivers/misc/transsion/shrink_slabd/` is an **unfinished, unvalidated source
checkpoint**, not a release module. Its explicit DDK target is outside the
board build, and `HOLD` also excludes it from automatic staging. It retains the
stock cloud setting ID/key but deliberately leaves direct reclaim synchronous.
Queue/busy fallback, memcg references, configuration races, freezer handling and
worker teardown need build/runtime tests before it can be deployed. No new
stock-module coverage is claimed for this checkpoint. The published v3b images
and OrangeFox E1/E2 remain unchanged.

The complete 202-file inventory still has these 14 unresolved v3b entries:

| Stock modules | Work still required |
| --- | --- |
| `gpueb`, `vcp` | Validate the actual MT6789 firmware/DT providers and shared exports; do not enable another SoC's coprocessor just to match a filename. |
| `mtk-scp-audio` | Complete the new target's build/API checks, probe error handling, memory and callback lifecycle validation before deployment. |
| `fpsgo`, `pnpmgr`, `tran_fre` | Port OEM performance policies and their missing private FPSGO interfaces; existing generic FPSGO is not an equivalent implementation of these policies. |
| `fair`, `trans_sched` | Adapt scheduler policies to the 6.12 scheduler and hook contracts, including the removed preemption hook and Transsion interface. |
| `aw862xx_haptic`, `fs3xxx_haptic` | Establish matching chip/DT, force-feedback ABI, calibration and firmware support. A related GPL AWINIC driver is not yet a validated stock replacement. |
| `look_around` | Convert page-based reference/migration behavior to the actual folio hooks without reusing obsolete page-flag bits. |
| `shrink_slabd` | Adapt asynchronous reclaim, memcg references, worker teardown and configuration callbacks; preserve synchronous reclaim when work cannot be queued. |
| `dev_gc`, `defrag_gc_ko` | Replace obsolete 4.19-only UFS/F2FS internal interfaces with safe 6.12 implementations and storage regression tests. |

There are no placeholder modules for these entries. Symbol-name availability
alone is not a CRC, ABI, policy or hardware compatibility check.

The final v3b filesystem has 226 files in 48,234,496 bytes and SHA-256
`bfbb37253ebd4496377767e239fc196e36dadafd1782e241116c49524438da6e`.
Its independent rebuild is byte-identical. On the final kernel/module pair,
the full two-stage guest loaded 118/118 early board modules and 190/200 late
automatic modules. The exact ten hardware-dependent failures were checked
explicitly and the nonzero modprobe status retained. The parallel-loading
QEMU-only subset passed 190/190 late automatic and 8/8 RC modules, six verity
mounts, CPU capacity/TKV checks, all four DMA heaps and zram LZ4. Final tranlog,
read-ahead, 19 storage modules and all 25 MET/API/dependency modules also passed.
All 34 host unit tests pass.

The earlier v3 baseline below documents the intermediate state before the
tranlog/read-ahead additions were included in the complete Kleaf distribution.

The initial complete v3 bundle has Image SHA-256
`46573f8919c92b76adc1c3b8559aacac634d7797e8a5da7d5dca5e893da7674e`.
Its staged ext4 contains 224 files in 48,234,496 bytes, SHA-256
`87ee06a36f603451ffbc991e932020be5ba57ed6f07d67b64d6718549d872a7e`.
Two independent builds of that filesystem were byte-identical.
An explicit `--max-filesystem-bytes` budget now makes the builder refuse an
oversized data area before creating any output. This limit excludes verity
hashtree, FEC, vbmeta and footer space; it is not a partition-resizing tool.

The disposable guest used the supplied Android first-stage init and vendor
module-loading script, a synthetic GPT/super image, six logical partitions,
EROFS/ext4 filesystems and a temporary RSA test AVB chain with dm-verity active.
It reached `/system/bin/init selinux_setup`, where a **test program** took over.
It did not run Android SELinux setup, the framework, SurfaceFlinger or SystemUI.

With synthetic 8-CPU 6+2 topology, CPUHVFS CSRAM/USRAM and bootloader TKV memory:

* All 118 first-stage board modules plus four QEMU VirtIO modules loaded.
* All six logical filesystems mounted read-only through dm-verity.
* The full automatic list loaded 189/199 late modules. The remaining failures
  are SCP plus eight dependents, and the firmware-dependent LPM platform module.
  SCP returns `-ENODEV` promptly without its hardware; QEMU's firmware rejects
  MediaTek's SPM SMC with `-1`. These failures are **not** counted as successful loads.
* A separately labeled **QEMU-only** test copy deferred those ten modules.
  Its 189/189 automatic modules and 8/8 `.rc` connectivity modules loaded,
  `modprobe` returned zero, all four DMA heaps existed, and zram used LZ4.
  This exception is not applied by the production staging tool.
* The governor, scheduler, task turbo, VIP engine, FPSGO, video-codec and core
  control module closure loaded with synthetic capacity/frequency tables.
  A malformed second-cluster capacity table was rejected three times without
  changing the live capacities or leaving partial registrations behind.
* E2's original 107 unsigned recovery modules passed 5,619 imported-symbol CRC
  checks against the v3 kernel and all 107 registered successfully on QEMU.
  This is not a physical recovery regression test.
* The patched MET plus all nine optional API modules and their dependency
  closure loaded on QEMU: 25/25 modules, 873 matching imported-symbol CRCs.
  The DSU guard requires an available, bound `arm,dsu-pmu` device before
  accessing implementation-defined DSU registers. QEMU no longer panics when
  MET is loaded without that device. Physical DSU profiling remains untested.

The test harness checks `modprobe` status and the loaded-module set, not merely
`vendor.all.modules.ready`: the stock script sets that property even on failure.
A negative control confirmed that an unexpected SCP load failure fails the test.

The new tranlog/read-ahead sources were additionally compiled against the
matching prepared v3 kernel and tested independently of the complete bundle:

* `transsion_tranlog.ko`: all 28 stock export names, 68-byte records, 256-KiB and
  32-KiB record FIFOs, two-iovec writes, copy faults, blocking/nonblocking reads,
  poll, binary events, TID list/consent ioctls, NV ranges and configuration
  callbacks. UID system works; app/shell reads and writes are rejected even
  if the vendor `.rc` sets device mode 0666. Consent defaults to disabled.
  Three complete unload/reload cycles passed. No uploader or network path exists.
* `read_ahead.ko`: stock size thresholds through 1 MiB, lower backing-device
  limits, both 6.12 folio/read-ahead hooks, read-only counters and three reloads.
  Synthetic ext4 files retained their hashes. This module remains optional.

Test-only clients and their requirements are in [tests/](tests/README.md).

## Inputs needed from the installed HiOS ROM

The supplied X6833B DLKM pair has now been inspected without mounting or
modifying it. The vendor image contains 202 module files, all byte-identical
to the stock binary reference used by this port. The main 178-entry load list,
dependencies and soft dependencies match the public startup reference.
There was no earlier public `modules.alias` copy to compare. Of the 202 files,
199 report kernel 5.10.209; `dev_gc.ko`, `defrag_gc_ko.ko` and `read_ahead.ko`
report 4.19.191+. These three are not compatible with the new 6.12 kernel.
The ODM image contains no modules. Both use ext4 without a journal, and the
observed module SELinux context matches the builder's vendor-file label.

The vendor image is 37,847,040 bytes, with a 37,167,104-byte filesystem data
area; the ODM image is 348,160 bytes. The full v3 guest filesystem does **not**
fit within the supplied vendor image's data area. A negative test confirms
the builder refuses that budget instead of silently producing an oversized
image. Live logical-partition geometry is still needed before making any
phone capacity decision.

Both supplied images have AVB hashtree/FEC descriptors, but `avbtool verify_image`
reports a hashtree/descriptor mismatch on both. The original image bytes still
match the uploaded archive. This is an integrity finding, not proof of a
particular cause; the images must not be presented as authenticated flash
inputs. Their build properties identify an Android 12 vendor component from
December 2024. Those component properties alone do not establish the active
HiOS system version.

Before building a phone boot candidate, obtain the active partition sizes,
boot/vendor_boot/DTBO, the vbmeta/vbmeta_system/vbmeta_vendor chain, vendor startup
files and a verified read-only capture or original ROM source for the DLKM pair.
Do not disable verity or substitute a synthetic vbmeta image to work around this.

From a Linux host with an already-authorized root OrangeFox connection:

```sh
python3 x6833b/collect-android-inputs.py /path/to/new-private-inputs
```

The collector checks X6833B identity, root recovery and the active `_a`/`_b`
slot, then reads only its allowlisted boot/DLKM block devices. Vendor configs
are copied only if the real vendor filesystem is already mounted read-only.
It does not invoke `adb root`, `su`, mounting, remounting, flashing or any remote
write, and does not read userdata, metadata, persist, NVRAM, serials or logs.
Missing block mappings stop collection rather than selecting another slot.
Review the generated manifest. Keep these proprietary inputs private; do not
commit them, attach them to a public issue or include them in source packages.
