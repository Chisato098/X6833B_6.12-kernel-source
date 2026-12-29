X6833B PMIF continuation -- NOT a validated stock SPMI replacement
================================================================

The 2023 multi-path composite is still a development candidate. The separate
spmi-mtk-pmif.c is an older single-path implementation, not the composite's
build input. Do not select one merely because the module filenames match.

Completed request/controller corrections
----------------------------------------

* Guard optional AEE calls at preprocessing time, consistently with the AEE
  header. A C ``if (IS_ENABLED(...))`` still requires the undeclared macro to
  parse when AEE is disabled. The full composite now batch-builds against the
  unchanged matching 6.12 configuration (63 imported CRCs including its
  providers); this compile fix does not validate IRQ teardown or stock hardware.
* Copy immutable match configuration into each controller's own allocation.
  Do not overwrite the controller's private data pointer with a shared static
  object containing MMIO mappings, locks and runtime state.
* Reject missing match data and a missing mandatory master mapping. Propagate
  clock lookup failures instead of accidentally returning an earlier success.
* Validate slave IDs BEFORE indexing the 16-entry route table, including the
  reset/sleep/shutdown/wakeup path. Check route bounds and both mapped banks.
* Require a non-NULL buffer and 1..4 bytes; no len-1 underflow, masked truncation
  or short request falsely succeeding. Serialize non-data commands with data
  transactions. Do not publish failed-read bytes after a hardware error.

The isolated composite builds with three actual matching providers and 335
matching imported-symbol CRCs in its closure. A guarded fixture compiles the
actual request functions and replaces only MMIO access with explicit RAM
register behavior. It passes 4453 assertions per insertion, three reloads,
including all 256 read/write opcodes and lengths 1..4, all invalid slave IDs,
zero/oversize/NULL arguments, error/timeout paths and controller isolation.
An unmarked-DT test proves refusal before any side effect. The standalone
composite is only passively loaded/unloaded; this is NOT a real PMIC probe.

The first fixture run panicked because the fixture called probe without the
driver-core dev.driver association required by of_device_get_match_data. That
fixture defect was corrected and the new complete matrix passes. The original
failed log remains; it is not passing evidence or a physical-phone failure.

Still unresolved
----------------

The global debug controller/buffers, external MMIO exports, route/monitor arrays,
NACK timers and callback lifetimes still need a coherent ownership/teardown
repair. RCS domains, IRQ wake references, clock/wakeup-source unwinding and
debugfs removal remain gates. RAM request tests do NOT exercise these lifetimes.
Old/new DT aliases, register tables, command completion semantics and all ten
stock exports require semantic comparison before any stock replacement claim.

The closer-generation GPL reference is MiCode/Xiaomi_Kernel_OpenSource revision
b183d9cceaeb4329781b597e4b520ea6a2687c7a (drivers/spmi). Its eight compatible names match
the pinned stock names, but its single-path structs/debug signatures differ
from this multi-path source. It must not be mixed with this header by filename.
The seven selected SPMI/META/binding reference files are Git-blob verified in
the lab; the parent recursive repository index was truncated.

No SPMI host was found in the inspected recovery DT. The stock row remains
UNRESOLVED and the composite is explicitly HOLD-guarded from Android/recovery
autoload and dependency inclusion. No DT alias or product list is changed.
