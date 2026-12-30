V908 fingerprint control candidate -- not a completed sensor/HAL port
===================================================================

This is a new isolated 6.12 control/identification implementation. It replaces
the common-v2 reference in the build-first batch only. Production Kbuild, DT,
staging, Trustonic firmware and authentication are unchanged. No userspace raw
SPI/image access, fabricated identification or successful authentication is
provided. The prior reference sources are retained, not overwritten.

Evidence and scope
------------------

The supplied stock tran_fp.ko SHA256 is
cbab193bcfc1b36620b63483a8742185b3f6f2796aef0ffb2b1aaed056b5b9b9.
Its REE chip-identification, control ioctl and event paths were compared with
its annotated instructions/relocations, not just its strings or export names.
GPL comparisons were pinned to ramabondanp/alps-kernel_device_modules commit
84492894fb76d032e38eeb726b6956b7c808a736 (tran_common) and
mt6789-transsion/android_kernel_devices_modules commit
183fc353b0176301abeeefe2a74ac60e3ec8ddc4 (tran_fp). Neither reference establishes
the fitted X6833B sensor or a complete V908 contract.

The candidate implements only the evidenced Goodix, Chipone and Silead REE
identification families. It requires an explicit experimental SPI node, board
reset/IRQ GPIO descriptors, a real fixed-voltage vmch supply with an explicitly
matching microvolt value, and one or more supported vendor properties. A vendor
property permits an identification attempt; it never supplies the identity.
Unknown IDs, missing resources, mismatched voltage and transport failures refuse
publication. Other stock sensor families are unsupported.

SPI transfers are pre-publication identification only, with separate DMA-safe
tx/rx allocations and checked errors. Afterwards clock control is a balanced
runtime-PM reference on the actual SPI controller owner; no private 5.10 fields
or scheduler shim is used. Image processing and authentication remain entirely
with the real secure client, whose handoff/clock ownership still needs validation.

Implemented control/event contract
-----------------------------------

* Detected vendor-specific misc node, restricted open, exact fixed-width ioctl
  matching and compat-pointer conversion; no dispatch by command number alone.
* Real regulator/reset/IRQ/wakeup operations, checked GPIO readback, disabled IRQ
  during reset/power-off, failed wake-registration unwind, controller PM refs,
  suspend refusal while the secure client holds a clock, and partial-probe cleanup.
* Actual display notifier, 16-byte route-30 netlink messages (IRQ=1, black=2,
  unblack=3), poll/cancel/blank-report events, fasync and queued HBM uevent export.
  Rapid panel transitions can coalesce to the most recent actual state, not an
  incorrectly reordered black/unblack pair. Full event-rate equivalence is open.
* Netlink registration uses kernel sender credentials/portid and the misc
  owner's UID, not a forged message-header PID. SELinux and the real Android
  service UID/permissions still need integration.
* Per-open sequence snapshots and retained kref state prevent an old fd from
  controlling a rebound device; IRQ/work/notifier/netlink resources drain before
  supplier release. Close clears pending session events and held input keys.
* Goodix KEY is the vendor enum, not Linux keycodes: stock .text 2648..26cc
  accepts HOME(1), POWER(2) and CAMERA(5); HOME maps to literal Linux code 254.
  POWER/CAMERA pulse only on a press. NAV(3..10) maps to up/down/left/right,
  volume-down/chat/search/volume-up, from .text 1c6c..1ccc, 486c..48fc and the
  common key table at .rodata 7f4. Finger up/down produce no input key.
* Silead IRQ_ON is 0x8001730b, NOT 0x730b (Sunwave CTRL_SPI_SPEED). The candidate
  refuses that colliding Sunwave command instead of activating the wrong ABI.
* Both supplied exports remain. yxy_test_func is an actual void no-op in the
  supplied module (.text 66c8), not an invented test/authentication result.

Deliberate refusal / remaining work
-----------------------------------

Goodix firmware-update state is not inferred from a zero-initialized byte.
Silead's 48-byte secure-client init layout and blocking wait handshake are not
validated; those encoded commands explicitly return EOPNOTSUPP, not a successful
dummy init. Unsupported vendor/scheduling/debug commands return errors. Secure
client metadata cannot overwrite the hardware-detected identity.

The supplied base DT only identifies /soc/fingerprint as mediatek,goodix-fp.
It does NOT prove the fitted sensor, board SPI/reset/IRQ/power wiring or secure
ownership. No DTBO, live sensor/HAL/TEE trace or physical device access was
established. Complete HAL init/TEE/panel/HBM, PM/fault/concurrency behavior and
all required stock sysfs/proc/permissions remain release gates. This candidate
is no longer reference-only, but is NOT stock-equivalent or phone-ready.

Tests
------

The actual identification header passes sanitizer tests of packet sequence,
known/unknown identities, output atomicity and reset/transport errors.
stock-fingerprint-build-tests.py reproducibly builds the actual driver, RAM
SPI/GPIO/IRQ/regulator/input/display fixture and static arm64 userspace client.
The fixture refuses anything except linux,dummy-virt with /remaining17-fixture
BEFORE resource registration. It never runs on a phone.

The actual external driver passes 2132 grouped userspace checks: three sensor
families over repeated probe/unbind/rebind, stale fds, exact ioctl/error paths,
real poll/input delivery, power-off/reset rejection, netlink payload/UID checks,
and SPI/regulator/GPIO faults. This runs with all17 candidates present. It is
RAM-provider evidence, not a physical fingerprint or secure authentication test.
