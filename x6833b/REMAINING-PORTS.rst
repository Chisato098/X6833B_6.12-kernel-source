Remaining 17 stock recovery ports -- development gates
=======================================================

Baseline: 209 pinned stock modules, 168 automatic stock rows, 6 optional,
3 built-in, 15 held and 17 unresolved. E3.1 boots according to its owner;
that report does not validate all module contracts. The 188 deployed module
files include dependency providers and are not a 209/209 completion count.

The following are the actual unresolved rows, not a list of dummy modules to
create. Each needs matching source contracts, safe initialization/failure/
teardown, matching 6.12 provider CRCs and appropriate runtime evidence. A
compile, symbol-name match or metadata index is never enough for autoload.

Current build-first checkpoint: batch-v18 compiles all17 candidates plus three
support modules, without build/dependency failures or reference-only rows.
Fingerprint is now an actual V908 control/identification candidate, not the
common-v2 reference or its scheduler shim. Grouped RAM tests pass2132 fingerprint
and31 actual main-charger OVP checks with all17 candidates, the real MMC bridge
and framework present. These are not17 completed stock-equivalent ports. Earlier
unchanged AutoK/class tests passed333/117 checks x3 and are not repeated by the
focused fingerprint/OVP run. The real connector guardian and several policy/
lifecycle contracts are still absent; physical HAL/TEE and DVFS remain unvalidated.
No row is promoted, no phone stage is changed, and no flash package is ready.

Current implemented continuation
--------------------------------

* ``meta.ko``: isolated usb_meta now retains both the stock underscore DT alias
  and existing hyphen alias. The stock 2048-byte append/space/wrap log ABI is
  implemented per device, with bounded 255-byte writes instead of inherited
  strlcpy/signed-char overflow. Actual callback/dummy-host tests cover normal
  and both factory modes: 112/241/241 assertions, each x3 reloads (1782 total),
  plus an unmarked-DT refusal. The temporary bootstrap/internal driver copy is
  replaced by one supported composite registration. Real dummy-host TTY payload
  and RAM-backed USB SCSI I/O now pass, including both selected ACM ports,
  reconnect and prior-owner refusal. Physical controller/ADB ownership, supplier
  hot-removal, suspend and the complete factory-host protocol remain gates.
* ``spmi-mtk-pmif.ko``: per-controller match state and request bounds/error
  corrections build with 335 matching closure imports and pass 4453 RAM-MMIO
  assertions x3. Global debug/routing/timer/IRQ teardown and stock register/DT
  semantics still prevent promotion. See drivers/spmi/PORTING.rst.
* ``fs3xxx_haptic.ko``: isolated FS3001 now validates checksum/header/12-bit SRAM
  bounds before I2C, chunks to controller write limits, rejects short transfers,
  propagates faults and reads back each RAM byte. Firmware processing is
  synchronous in its sleepable caller; only successful probe queues RAM work,
  and retries are per-device/stopped on removal. The real device probe now
  initializes runtime state before IRQ/FF/LED publication and uses common
  partial-state-aware teardown for input, timers, workqueue, sysfs and per-device
  QoS/wakeup ownership. All 65 data sysfs callbacks use their own device. DT
  bounds, alternate-I2C reservation and init I2C-error propagation are repaired.
  Guarded full-probe tests use actual framework APIs with only RAM suppliers.
  The actual stock proc/mmap ring transport now uses private bounded traversal,
  real I2C, independent VMA/module lifetime and serialized producer ownership;
  shared pointers and the global debug buffer are removed. Matching isolated
  builds have128 imports. Independent per-effect FF slots, one ordered RAM/RTP
  worker, generation cancellation and selected-ID stop/erase now pass real evdev
  upload/play/close/copy-fault/multi-owner/timer/stream/removal tests. Checked
  diagnostic ADC/offset/LRA and trim arithmetic retain errors and restore state.
  Haptic command sysfs now has bounded queues, strict parsing and exclusive
  timer/work/wakeup ownership; real FF/sysfs/stream/removal tests cover it.
  Stock F0 data modes and bounded /chosen boot-token input are now implemented;
  malformed input never silently falls back to a different calibration source.
  Other hardware controls, physical calibration, full stock diagnostic semantics,
  suspend, real firmware and physical motor behavior still prevent promotion.
  No firmware is synthesized/imported. See FS3001 STREAMING.rst and PORTING.rst.

Source/interface work still needed
----------------------------------

* ``gpueb.ko``: actual reserved-memory parser now accepts the established old
  underscore tables, validates IDs/names/counts/whole address range BEFORE any
  allocation/map/publication and unwinds pre-publication failures. The actual
  OF parser/getters pass 5083 RAM/fault checks x3 plus guard refusal; the layout
  validator passes ASan/UBSan. Numerical range is NOT proof of an owned physical
  reservation. The actual logger now has bounded ring reads, real copy/poll and
  generation-safe VFS/devres lifetime, validated initialization and a fully
  initialized enable/disable message; separate guarded RAM tests cover its errors
  and teardown. The actual IPI OF parser now validates full tables, channel/name/
  mailbox/bitfield/slot bounds before publication and unwinds allocation faults;
  125 guarded DT/fault vectors pass three reloads. The actual send wrapper now
  validates requests and attempts power release after failed send/ACK; RAM-only
  supplier traces cover both options, contexts and error combinations. Full probe-error/remove,
  mailbox resource/IRQ/protocol ownership, genuine IPI and
  firmware/power ownership, raw-pointer clients and firmware
  remain unresolved. Preserve GPU secure-bus protections. See GPUEB PORTING.rst.
  Timesync now validates the timer pin's actual mapped extent and owns its
  timer/work through devres; guarded layout/suspend/resume/unbind tests pass
  106 checks x3. Parent/timesync object checks pass without disabling DWARF or
  symbol versions. This is not full GPUEB link/probe or physical I/O evidence.
  A subsequent byte-length repair and tests with the real matching mailbox
  provider on RAM pass117 checks x3 (80 matching closure imports), including
  exact-byte and default word-copy paths rather than only a writer mock.
  Error-aware writes now stop at the first failure, retain pending snapshots,
  unwind failed initialization and report PM errors with retry/refresh recovery;
  the extended supplier-fault matrix passes339 checks x3. This is still not the
  firmware/GHPM protocol or a complete parent/common-core teardown implementation.
* ``fair.ko``: a new actual 6.12 implementation now provides all nine stock
  exports, scene/UID/key-task proc controls, reference-owned thread discovery,
  CPU-selection checks, real FIFO/affinity changes and owned-state restoration.
  The genuine restricted discovery hook runs in three fresh eight-CPU QEMU
  boots, with131 user-client checks each;43 matching candidate imports. It does
  not force-unregister restricted hooks or transplant 5.10 task offsets. Source
  is drivers/misc/transsion/tran_sched under kernel_device_modules-6.12; see its
  PORTING.rst for evidence and deliberate safety differences. Init/operation
  faults, concurrent role/cpuset/hotplug behavior, SurfaceFlinger and Android
  permissions still need coverage. Its exported CPU-selection callback has no
  in-tree consumer and is NOT claimed active placement. Staging remains guarded.
* ``mtk-mmc-autok.ko``: a new typed implementation retains the18 export names,
  implements bounded SDR104/HS200/HS400 scans, atomic rollback/quarantine and
  vcore intersections. It does not retain the old msdc_host/result ABI. The real
  experimental MMC bridge builds/loads with owned host/PM/CQE/retune handling;
  initial tuning does not assume mmc->card is already published.333 exported-API
  RAM checks x3 pass, not the bridge's physical IO. A real coordinated DVFS owner,
  physical eye margins and complete provider-fault/mode policy remain gates.
  See drivers/mmc/host/AUTOK-PORTING.rst; no storage image is replaced.
* ``tran_chg.ko``: implement all nine stock policy/data exports, JEITA/PCB
  thermal/current/topoff limits and aging/coulomb accounting with real charger,
  thermal and algorithm providers. Newer Transsion tc_* policy is a reference,
  not a drop-in struct or a reason to omit safety protections. A new guarded
  candidate now batch-builds with the real aging/charger providers. It implements
  bounded policy requests, PCB clamping, real gauge/counter accounting and
  capacity/factory controls, not the old private struct layout. Actual main
  charger/algorithm call-site integration, complete stock thermal/bypass/topoff
  behavior and combined runtime evidence remain required. See power/supply/
  TRAN-CHARGE-PORTING.rst; compilation does not promote the row.
* ``tran_battery_aging.ko``: depends on tran_chg; preserve battery_fg_aging and
  all stock module tables, counters and reset/calculate sysfs behavior. A new
  actual estimator/control candidate batch-builds against matching 6.12. Its
  pinned numerical tables are extracted into the build directory, never replaced
  with guessed calibration. The experimental tran_chg now registers a typed
  source; real gauge/counter equivalence and battery-ID selection remain
  unresolved. Missing measurements return errors, not fake data. See power/supply/
  AGING-PORTING.rst. No new kernel runtime tests yet.
* ``tran_auto_test.ko``: retain its four exports and factory PSY/sysfs semantics,
  TCPC/adapter/charger/framework notifiers and safe supplier-reference/work
  teardown. Do not map unsupported vendor PSY properties to successful no-ops.
  A guarded 52-field candidate now batch-builds with its typed charge dependency;
  available values come from real suppliers and unsupported fields fail.
  Publication/withdrawal and per-device control routing are implemented, but
  the full field/unit/enum contract, actual factory function/USB consumers and
  combined notifier/removal tests remain open. See TRAN-FACTORY-PORTING.rst.
* ``tran_otg.ko``: preserve all six exports, voltage/temperature/current limits,
  e-marker/adapter behavior, timers and emergency VBUS-off decisions. Requires
  actual charger/adapter callback contracts and failure/unplug tests. A new
  experimental source implements these controls using owned suppliers and the
  shared connector lease, not independent sourcing permission. It compiles and
  loads, and refuses absent suppliers; full probed/error/PM/physical validation
  and the real controller guardian remain gates. See OTG-USB-PORTING.rst.
* ``usb_switch.ko``: D+/D- mux, RF charging detection/reset, PSY notifier and
  delayed-work policy depend on tran_auto_test and the charger/RFC stack.
  Keep normal USB/ADB and protection ownership intact on every failure. A new
  source implements generation-tagged exclusive leases, RFC callbacks, real
  mux/reset controls and withdrawal. It still cannot grant permission without
  the actual main-controller guardian. Successful loading/absent-device refusal
   does not establish pin routing or successful physical protocol behavior.
   The actual main framework's checked OVP repair now refuses unknown PMICs and
   propagates hardware/readback errors. That is NOT a guardian; MT6366 ownership
   is still unsupported. See power/supply/CHARGER-OVP-PORTING.rst.
* ``mtk_tran_hvdcp20.ko``: compare the pinned GPL tc_hvdcp20 algorithm/HAL with
  the stock 58-function policy, ramp/reset/timer and charger-setting behavior.
  A real algorithm now uses the existing voltage component with class operations,
  settings/state/monitor/reset, checked current/CV/MIVR, typed charge/factory
  policy and a shared connector lease. It compiles/loads but lacks full stock
  policy/probed fault/PM and physical evidence; no real OVP/bypass/controller
  guardian is invented. See power/supply/FASTCHARGE-PORTING.rst.
* ``mtk_tran_tc30.ko``: compare the corresponding GPL tc_tc30 algorithm/HAL
  against the stock53-function policy. A separate real algorithm now provides
  settings/state/monitor/reset around the stock GPIO/7.5V voltage transaction,
  using actual charger ops rather than guessed property IDs. It has the same
  real guardian, full policy and probed fault/lifecycle gates as HVDCP20.
  No physical high-voltage test until provider/fault/thermal contracts pass.
* ``rfc_ta.ko``: stock has a charger/prop_ta I2C protocol with watchdog, reset,
  version/status/current/voltage/temperature operations. A new V908 source now
  implements its actual CRC8 framing/register operations, checked bridge cleanup,
  bounded readback and typed exclusive ownership. It replaces the RS4 reference
  in the experimental batch, not in staging. The real factory/USB/protection
  owner and authentication remain unresolved; absent ownership refuses I/O.
  See power/supply/RFC-PORTING.rst. No physical negotiation was performed.
* ``pca_rfc_ta.ko``: adapter/TCPC wrapper needs the real rfc_ta/prop_ta and
  factory-policy contracts. A new typed wrapper implements capability/firmware/
  measurement/watchdog/RFC-reset operations and receives real TCPC events through
  the PD adapter notifier. Old USB-switch offsets and factory property numbers
  are not transplanted. Full factory/USB/authentication integration, combined
  lifetime/fault tests and the separately built adapter-class candidate remain
  gates. See power/supply/PCA-RFC-PORTING.rst; this is not a finished stock port.
* ``tran_expand_key.ko``: six exports implement manual-hang and PMIC long-press
  functionality, not merely ordinary key input. A new guarded platform candidate
  implements the actual gesture, PMIC duration/debounce, long-press sync/restart
  and cloud controls, with real input and mrdump providers. Batch-v4 compiles it;
  experimental DT, exact monitor coordination, supplier/PM/fault integration and
  combined inert-provider tests remain gates. See misc/transsion/tran_expand_key/
  PORTING.rst. No reboot, gesture or kernel runtime test was run for this batch.
* ``tran_fp.ko``: preserve SPI/panel/HBM events, power/IRQ/wakeup, poll/ioctl/
   compat-ioctl and actual Trustonic fingerprint transport/device protocol.
   The batch now selects tran_stock's actual V908 identification/control port,
   with owned suppliers and grouped real-driver ioctl/poll/input/netlink/error/
   withdrawal tests. It no longer uses common-v2 or rs4_tee_sched. Exact ioctl
   encoding and Goodix vendor-key mapping come from supplied stock instructions.
   Fitted sensor/wiring, complete Silead init/wait, stock HAL/TEE/panel/HBM and
   physical PM/lifecycle remain gates; unsupported paths return errors. See
   input/fingerprint/tran_stock/STOCK-PORTING.rst. This is not a finished port.
  No security/authentication check may be bypassed or fabricated to claim a port.

Working rules
--------------

Keep E3.1, its matching kernel, all 187 non-TKV baseline modules and rollback
artifacts immutable. Keep disposable fixtures outside every phone stage. Add
new output names rather than overwriting failed tests or existing releases.
No new firmware, old 5.10 binaries, force-loading or vermagic/CRC patches.
Record completed work and exact remaining gates in the lab checkpoint; do not
convert this backlog or the stock contract index into a completed-port claim.
