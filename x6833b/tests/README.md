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

`fastcharge-voltage-test.c` compiles the actual developing voltage component
and calls the real hardened charger class with RAM-only charger operations.
It tests HVDCP20/TC30 requests, four provider topologies, supplier/policy errors,
cancellation, reset faults, reference balancing and actual SRCU provider
unregister. Supply the genuine matching `charger_class.ko`, the fixture and
the isolated `tran_fastcharge_voltage.ko`; use `fastcharge-voltage-test.sh`.
The fixture requires the `linux,dummy-virt` model AND a
`/fastcharge-voltage-fixture` DT marker before creating providers. The negative
script proves refusal without that marker. These tests are not full stock
charging algorithms, actual USB ownership/OVP/thermal policy or hardware tests.

`gpueb-memory-test.c` compiles the actual GPUEB reserved-memory parser/getters.
Real OF properties exercise both table spellings, ID/count/name/range errors,
allocation/mapping faults and repeat initialization. Only mapping/allocation
are redirected to faultable RAM helpers. The fixture requires the dummy QEMU
model and `/gpueb-memory-fixture` node with explicit expected-error test cases.
Its clear function is fixture-only, not safe product teardown of live firmware
clients. Run `gpueb-memory-test.sh`, or the negative script without its marker.
It does not load GPUEB IPI/logger/firmware or prove physical reservation ownership.

`gpueb-logger-test.c` compiles the actual logger/misc/sysfs implementation with
RAM shared memory and explicit scripted IPI outcomes. It refuses any non-dummy
machine or missing `/gpueb-logger-fixture` marker. The static native-TLS arm64
`gpueb-logger-io.c` client uses real read/poll/sysfs/fork/mprotect and devres
removal: exact/wrapped data, bad shared geometry/cursors, complete/partial copy
faults, enable/disable/error transport, async readiness, stale-file generations,
publication failures and removal while an IPI sleeps. Run the positive and guard
scripts with the matching fixture/client. Neither fixture nor this logger work
is a complete GPUEB module, physical IPI/firmware or reserved-memory proof.

`gpueb-ipi-table-test.c` compiles actual `gpueb_ipi.c` using the common mailbox
and IPI ABI headers. It tests real OF scalar/table/name parsing, bounded offsets,
lookups, all 43 table/name allocation failures, rollback and concurrent init.
Mailbox, IRQ, IPI registration and mapping suppliers REFUSE every call. Power
and send suppliers also refuse calls during parser cases; a separate wrapper
test scripts their statuses in RAM to check context/argument validation and
balanced acquire/send/release on failures. It requires `linux,dummy-virt` plus
`/gpueb-ipi-table-fixture`, and the negative script proves refusal without that
marker. `gpueb-ipi-table-run.py` creates 125 DT/fault vectors and records exact
source, fixture, kernel and raw-log hashes. Pass it a new evidence label, the
matching fixture `.ko` and `--lab` (or set `LAB`). Compile the fixture against an
immutable copy of `gpueb_ipi.c` and its `gpueb_ipi.h`, `gpueb_helper.h` and
`ghpm_wrapper.h`, plus the device-module include and mt-plat include directories.
This is not a full GPUEB link, real mailbox activation or firmware validation.

`usb-meta-test.c` compiles the actual META driver with registration suppressed.
With `transport=1`, `meta-port-test.sh` additionally uses the original signed
matching `cdc-acm.ko`, `dummy_hcd.ko` and the static arm64 `meta-io.c` client.
It transfers exact binary payloads through both selected TTY ports and real USB
SCSI READ10/WRITE10 against a RAM-backed file, including re-enumeration. The
prior-owner composite must remain bound when META is refused. Use NDK r26 static
libc with `-fno-emulated-tls`; the client's aligned native TLS counter satisfies
Bionic's 64-byte arm64 TLS requirement. The client checks both the dummy DT model
and marker, and refuses a non-dummy SCSI provider or non-RAM backing filesystem.
These are not physical controller, suspend or OEM/factory authentication tests.

`fs3001-lifecycle-test.c` compiles the exact candidate source snapshots and calls
the real FS3001 probe/unwind/remove with RAM-only I2C/GPIO/IRQ suppliers. The
input/FF, LED, sysfs, wakeup, CPU-latency QoS and workqueue APIs are not replaced.
It covers early deferral, qualification/reset/programming failures, IRQ-map
failure, complete probes with/without IRQ, safe alternate I2C ownership, blocking
LED callbacks, per-device sysfs, nested QoS and pending timer/work removal. A
FF upload stores independent effects without waiting for the current effect timer.
Run `fs3001-lifecycle-test.sh`; the negative script must refuse an unmarked DT.
Both require `linux,dummy-virt` plus `/fs3001-lifecycle-fixture` before registering
any suppliers. The independent `fs3001-ram-test.c` retains loader/readback/fault
regressions. Neither test supplies real firmware or establishes motor,
calibration or safe physical device operation.

`fs3001-stream-io.c` and `fs3001-stream-test.sh` extend the marked lifecycle
fixture with `transport=1`. Build the client as static arm64 with native TLS
(`-fno-emulated-tls`, alignment >=64), and compile the fixture against the exact
isolated candidate snapshot including `fs3001_stream.c`. Exercise real
`/proc/tiktap_buf` open/write/mmap, stock doorbell lengths, malformed shared
fields, exact I2C payloads, short/failing transfers, FIFO timeout, cancellation,
sysfs/LED/FF/IRQ producer exclusion, forked/split mappings and removal with live
VMAs. The fixture's reload path uses the real validated RAM loader with only
address-test bytes. Its suppliers and client refuse an unmarked/non-dummy DT.
The fixture, client and isolated candidate must never enter a phone stage.
These are transport/lifetime tests, not complete stock firmware, FF/RTP,
calibration, suspend or physical haptic validation.

`fs3001-ff-io.c` and `fs3001-ff-test.sh` run the actual evdev ABI against the
marked lifecycle fixture with `transport=1 ff_tests=1`. They cover independent
effect IDs/owners, copy-in/out faults, failed-upload rollback, active updates,
RTP firmware lookup/exact I2C, stop and cross-mode cancellation, timer generations,
programming faults, close/flush during streaming, slot reuse and live-fd removal.
Use a static arm64 client with native TLS alignment>=64. Only a64-byte address-test
fixture is supplied to the guest firmware loader, never real or generated phone
firmware. `fs3001-rtp-test.sh` also exercises actual FIFO/F0/diagnostic helpers and
measurement/cleanup failures using the same RAM-only suppliers. None belongs in
phone staging or establishes physical motor behavior.

The FF client also exercises actual `haptic_audio` sysfs command handling, including
NOP/zero-play stop, queued play/gain/stop, invalid and overflowing fields, producer
exclusion, asynchronous I2C failure, streaming takeover and active-timer removal.
The lifecycle fixture checks the64-entry queue boundary using the real allocator
and list code. `test_fs3001.py` sanitizer-tests the shared bounded decimal parser.

The bootf0 continuation additionally probes the actual stock mode0/1/2 selection
and rejects invalid DT mode/trim inputs. Its RTP fixture consumes actual OF
properties for decimal/octal/hex/zero/byte-limit values, absent keys, duplicates,
overflow, signs and malformed property extents. The shared command-line parser is
ASan/UBSan tested over every byte value and every supported property length.
These tests do not provide a bootloader-measured trim or physical calibration.

Pure host tests require Python 3.10+, pyelftools, OpenSSL, clang and a C compiler:

```sh
python3 -B -m unittest discover -s x6833b -p 'test_*.py'
```
