FourSemi FS3001 incremental port -- NOT a deployable driver yet
============================================================

Source provenance
-----------------

The five .c/.h files originate from the GPL kernel source repository
https://github.com/MiCode/Xiaomi_Kernel_OpenSource at commit
b183d9cceaeb4329781b597e4b520ea6a2687c7a, directory
drivers/input/fs3xxx_haptic_31. The original driver declares MODULE_LICENSE("GPL").
No firmware, recordings, keys or binary modules were imported. The lab keeps the
unaltered reference, Git-blob checks and SHA-256 manifest separately. Its recursive
repository index was truncated; only the explicitly selected source files were
downloaded and individually verified.

Current changes
---------------

* Canonicalize imported CRLF source to LF in Git and remove trailing whitespace;
  the separately pinned reference files remain byte-unchanged.
* Add explicit GPIO and pinctrl consumer headers.
* Use the Linux 6.12 one-argument I2C probe and void remove callbacks.
* Let devres release managed GPIOs; devm_gpio_free no longer exists in 6.12.
* Process RAM firmware synchronously in its sleepable work/sysfs caller, so
  cancellation drains processing rather than only an asynchronous launch.
* Use GPIOF_IN for the legacy IRQ GPIO request; GPIOF_DIR_IN was removed.
* Validate the complete checksum/header/12-bit SRAM range before any register
  access. Chunk writes to adapter limits, reject short I2C transfers, propagate
  register failures and verify every byte through RAM readback before success.
* Keep negative transfer status in signed fields. Queue RAM work only after
  successful probe, retain bounded per-device retries and stop them on removal.
* Initialize all locks, wait queues, work, timers and the ordered workqueue before
  IRQ/FF/LED publication. Publish sysfs/LED only after hardware and input setup.
  Every failed probe uses the same partial-state-aware cleanup as removal; input
  unregister/free is explicit and the IRQ handler is drained before work state.
* Withdraw and drain sysfs/LED/input producers, wake blocked FF uploads, stop
  timers before cancelling work, destroy the queue, release queued audio/RTP
  allocations, and balance the owned wakeup source and per-device nested QoS
  request. No managed allocation is manually freed while framework callbacks
  may still use it. Gain work and the firmware work are both drained.
* Use brightness_set_blocking for the sleeping I2C LED operation. Reject FF
  requests during teardown, invalid custom-data lengths and out-of-range effect
  array accesses. Remove an inherited double-unlock on interrupted FF upload.
* All 65 I2C sysfs data callbacks resolve their own device. Remove the legacy
  global device publication and use per-call, not shared, debug-format buffers.
* Preserve GPIO probe deferral, never select partial pinctrl state arrays, and
  distinguish the old explicit reset states from a core-managed default pinctrl
  binding. Chip revision/qualification/reset errors now fail the actual probe.
  An explicit alternate I2C address is reserved with the real I2C core instead
  of mutating the primary client's address; sysfs remains on the original device.
* Retain the first hardware-programming I2C error across inherited void init
  helpers and fail before interface publication. Bound register bit-field DT
  entries, RTP timing indices, FF effect counts/pattern allocations, repeat and
  brake lengths before using them. No inherited buffer overflow is preserved.
* Replace the inactive FS_HAPSTREAM branch with an actual proc/mmap transport in
  fs3001_stream.c. Preserve the stock pathname, doorbell write lengths, fixed
  16-KiB/16-slot layout and 1000-byte payloads without publishing or following
  shared pointers. Snapshot and validate each frame before bounded real I2C,
  propagate transfer/programming/cleanup failures and acknowledge only accepted
  frames. Give proc files/VMAs independent ring references and pin the module
  across forked/split mappings after device removal. See STREAMING.rst.
* Serialize the streaming claim against sleepable sysfs/LED/firmware callbacks
  and atomic FF producers. Drain old work/IRQ/timers, gate every published
  hardware attribute, and reject competing requests instead of corrupting the
  active stream. FF playback no longer waits for a timer under input event_lock;
  generation checks invalidate old timers. Cleanup failure invalidates RAM state.
  A possibly delivered but failed GO write cannot leave a cached standby flag
  suppressing the recovery stop.
* Add independent FF effect storage and immutable requests, selected-ID stop/erase,
  active uploads and one common ordered playback worker. Atomic input callbacks
  only publish commands; upload copies do not wait behind a long FIFO transfer.
  Close/flush releases effect slots even while streaming owns the hardware.
  Generations cancel old firmware/timers and prevent duplicate cross-mode replay.
* Use the stock three-entry RTP filename table and stock RAM remap switch without
  mutating uploaded IDs. The actual board overlay uses boundary0/max3 and three
  timing entries, not the unrelated Xiaomi193-entry table.
* Use one bounded RTP writer with immutable firmware ownership, exact I2C counts,
  completion/timeout/cancellation/error reporting and balanced QoS/wakeup. IRQs
  acknowledge/report errors instead of copying shared or freed payload buffers.
* Validate oscillator/F0/LRA arithmetic and ADC measurements, restore saved
  diagnostic hardware state, fail invalid offset calibration at probe, and
  propagate split-write/cleanup/gain/voltage errors. RAM sysfs reads are page-bound.
* Replace unsafe haptic_audio command handling with bounded64-entry storage,
  immutable worker snapshots, strict overflow-safe six-field parsing and explicit
  producer ownership. NOP/zero-play stop no longer unlock an unowned mutex; stop
  drains timer/work, releases wakeup and cannot stop another FF producer. Keep
  atomic FF/LED/sysfs competitors out and drain this owner before streaming.
  Programming/IRQ faults stop the engine, retain errors and withdraw ownership.
  Serialize sleepable sysfs transactions, including against LED/firmware calls.
* Match the pinned stock F0 data-mode branches: mode0 does not measure at probe;
  mode1 reads one bounded, whole-token base-0 byte from /chosen bootargs and only
  calibrates when it is absent; mode2 uses nonzero DT data without an invented
  zero-value fallback. Keep the existing stock probe's0x90 initial trims. Reject
  malformed/duplicate/overflowing strings and out-of-range DT modes/trim values.
  Never cache/copy the command line globally or log its contents. Node ownership
  is local to probe. Host and actual OF/I2C tests cover this continuation; see the
  lab's bootf0 matrices for the current runtime verification state.

These are initial kernel API adaptations, NOT evidence of stock compatibility.
There is deliberately no production Kconfig, DDK target or load-list entry.
Build only as an isolated composite:
fs3xxx_haptic-y = fshaptic.o fshaptic3001.o fs3001_stream.o fs3001_ff.o.

Build evidence (2026-12-30)
--------------------------

The isolated composite compiles against the unchanged matching v3b kernel with
128 matching imported-symbol CRCs. The
RAM-loader fixture retains 1576 assertions per insertion (three reloads), plus
guard refusal. The separate lifecycle fixture executes the actual complete
device probe/error/remove callbacks using genuine kernel I2C/GPIO/IRQ/input/
LED/QoS APIs and only inert RAM suppliers. It is not a substitute implementation
of those callbacks. Detailed versioned build manifests and raw-log matrices are
kept outside staging. The audio-v2 lifecycle/streaming fixture has162 matching
imports and passed1017 lifecycle assertions per insertion, three reloads, plus
unmarked-DT refusal. Counts changed after removing global-publication assertions;
they are not a measure of stock feature completeness.
This includes real alternate-address conflict/refusal/release, generic default
pinctrl versus GPIO handling, malformed DT range/bit fields, failures inherited
void programming helpers used to swallow, and nonblocking independent FF uploads.
The bootf0 lifecycle and loader fixtures have164 and113 matching imports. The earlier
matrix-v1 guests passed, but their runner's reused marker variable caused its
postprocessor to fail; matrix-v2 corrected that parser, and matrix-v3 exercises
the stronger current source and fixtures. Failed wrappers are not current passes.
The separate static arm64 streaming client uses real proc/write/mmap/fork and
framework calls against the RAM supplier; native TLS alignment is checked.
Successful transport, bounds/error and retained-mapping tests are still not
physical or real-firmware validation. See the lab's versioned raw-log matrices.
The RTP/calibration/diagnostic fixture passes2676 assertions per insertion x3.
The separate real evdev client exercises upload/play/stop/erase, multiple owners,
copy faults, firmware loading, in-flight cancellation, timers, streaming exclusion,
close/flush, slot reuse and device removal. Its marked RAM supplier uses only
deterministic address-test bytes, never synthesized phone firmware.
The same client additionally uses real command sysfs calls for malformed/overflow
inputs, zero-play NOP/stop, queued play/gain/stop, competing FF requests, asynchronous
programming faults, streaming takeover and removal with an active command timer.
It remains UNRESOLVED and held from automatic staging, including dependency
closure; a complete RAM probe is not the complete stock 123-function contract.

Outstanding gates
-----------------

* Compare the stock 123-function contract, register/DT parameters, calibration,
  LED and force-feedback interfaces against this different vendor edition.
* The proc/mmap streaming implementation is no longer silently omitted, but its
  guarded RAM transport tests do not establish physical FIFO timing, suspend,
  stock userspace compatibility or complete firmware/motor behavior.
* Review pinctrl versus managed GPIO operation on the MediaTek board.
* Continue failure/teardown review for all remaining hardware/firmware paths.
  Core probe, FF/LED publication, IRQ/work/timer, proc/mmap mapping lifetime and
  per-device sysfs/QoS ownership have explicit implementations. This does not
  establish the complete stock FF/diagnostic/calibration behavior. Never enable
  an inherited placeholder path or claim success for an unimplemented ioctl.
* Continue control/diagnostic review, particularly remaining direct register,
  gain/sequencer/continuous-play error propagation, reset/RAM state, suspend and
  physical bootloader calibration equivalence. Implemented bootargs/command/RTP/diagnostic
  tests do not establish physical timing or motor equivalence. No phone firmware
  was reconstructed.
* Test using guarded RAM-only providers before any physical haptic test. A
  hardware-free module insertion would not test a successful device probe.

Keep the stock row unresolved until an implementation and appropriate evidence
justify a held candidate. Never autoload this source as it stands.
