# Disposable-guest tests

Do not insert `tranlog-test.ko` on a phone. It generates synthetic telemetry,
sets a synthetic TID's consent state, and registers test-only NV watch entries.
It is intentionally absent from the production Kleaf targets and load lists.

`tranlog-test.c` imports all 28 X6833B tranlog exports. Build it against the same
prepared BSP output and toolchain as `transsion_tranlog.ko`, passing the provider's
`Module.symvers` using `KBUILD_EXTRA_SYMBOLS`. `Kbuild` supplies the private header.
Build `tranlog-client.c` as a static AArch64 executable with a Linux libc sysroot.

The RAM-only QEMU guest needs the matching Image, both modules, the client at
`/tranlog-client`, Android toolbox/toybox, and text module metadata under
`/vendor/lib/modules`. Run `tranlog-test.sh`. Success is `TRANLOG result=0` with
three `TRANLOG client=0` records and no kernel warnings, panic or symbol errors.
The test covers record boundaries and FIFO capacity, two-iovec writes, read/poll,
copy faults, binary event fields, NV range validation, synchronous notifiers,
configuration, TID lists/consent, denial to app/shell UIDs and three reloads.

`read-ahead-test.sh` needs a disposable ext4 image at `/ra.ext4`, containing
`small` (16 KiB), `medium` (256 KiB), and `large` (4 MiB), with checksums at
`/ra.sha256`. Supply loop2 (7:16 when `loop.max_part=7`), an empty `/data` directory,
and the matching `read_ahead.ko`. The script mounts that RAM-backed image read-only,
checks both hook counters and file hashes, and reloads the module three times.
Success is `RA result=0`; read-only sysfs writes must be rejected.

`scp-audio-iter-test.c` tests the real Linux 6.12 iterator API without loading
SCP or any audio hardware driver. Select it with `X6833B_TEST=scp-audio-iter-test`
when building this directory against the matching prepared kernel. The RAM-only
guest needs the test module at `/scp-audio-iter-test.ko`; run
`scp-audio-iter-test.sh`. Each successful insertion runs 23,325 cases covering
every ring offset, count and two-vector split for sizes 1 through 16, both copy
directions, invalid geometry, and genuine partial user-copy faults across an
unmapped page. A fault must rewind the iterator, including when the ring wraps.
The script checks read-only counters and three reloads (`DRIVERS result=0`).
These are copy-helper tests, not a claim of working SCP firmware or PCM audio.

`chg-det-test.c` supplies real IIO, regmap, power-supply, software-node and IRQ
domain objects backed only by RAM. Build it separately from `mtk_chg_det.ko`
against the same prepared kernel, and supply both modules at the guest root.
`chg-det-test.sh` checks 322 cases per insertion, three reloads: deferred probe,
missing-IRQ unwind after notifier registration, the legacy ADC scale and errors,
an actual threaded IRQ on a chip that requires ONESHOT, PMIC-read failure without
a false unplug, plug/unplug transitions, notifier work, and provider removal.
It does not run power-off charging mode, use charger hardware or establish safe
physical charging. Both fixture and script refuse a non-QEMU DT model before
registering synthetic providers. Neither fixture nor held driver is autoloaded.

`recovery-modules-test.sh` expects the exact staged module files/metadata under
`/lib/modules`, plus `recovery-optional.load` generated from `recovery.json`.
It tests automatic and optional phases separately, rejects several held/test
drivers, and checks four DMA heaps and zram LZ4. Hardware-free loading in QEMU
does not prove successful hardware probes or the completeness of the recovery.

`fox-testfb.c` is the RAM-only display fixture for the combined E3 QEMU test.
Build it independently with `build-recovery-local.py` against the exact paired
kernel; it must not enter module staging or production targets. It checks the
DT model before allocation/registration. `fox-testfb-negative.sh` needs the
deliberately wrong model `opencode,display-guard-negative` in a diskless QEMU
guest and verifies `-ENODEV`, no misc device and no loaded fixture module.
Positive coverage is real OrangeFox ioctl/mmap/framebuffer access in the combined
mount test. See `recovery/e3/combined.py`, `combined-{prepare,report}.sh` and
`check_log.py`; their success is not a physical display/authentication test.

`tkv-test.sh` is a diskless-only before/after regression test for E3's fatal
first-stage TKV failure. Supply the original and corrected genuine 6.12 modules
as `/tkv-before.ko` and `/tkv-after.ko`, with `pass` or `fail` in their respective
`.expect` files. The QEMU DT uses `model=linux,dummy-virt`, while separate cases
exercise the LK-rewritten external model, exact X6833B boot token, and plain
reserved-memory node. Supply a synthetic 32 KiB RAM region at 0xffff7000 with
`fixture=reserved-memory` and a hidden fingerprint record. Eighteen DT/bootargs
cases compare three insertions per module, proc filtering, mode and unload.
The negative cases retain rejection of unsafe memory and wrong/duplicate board
or address arguments. Never use phone boot properties as test fixture data.

Pure host tests require Python 3.10+, pyelftools, OpenSSL, clang and a C compiler:

```sh
python3 -B -m unittest discover -s x6833b -p 'test_*.py'
```
