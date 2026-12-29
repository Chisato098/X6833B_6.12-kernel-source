X6833B GPUEB continuation -- NOT a complete stock replacement
============================================================

The newer mtk_gpueb source is not interchangeable with the stock gpueb.ko.
Both names are now explicitly held from phone staging, including dependency
closure. No DT alias/product list is added and no firmware is synthesized.

Reserved-memory initialization corrections
-------------------------------------------

The actual gpueb_reserved_mem_init path now validates all input before table
allocation, mapping or publication. It accepts the established older underscore
gpueb_mem_table/gpueb_mem_name_table pair as well as the newer hyphen pair,
but rejects two competing table bindings. This older spelling is established
by the pinned stock contract and GPL MiCode revision
b183d9cceaeb4329781b597e4b520ea6a2687c7a, drivers/gpu/mediatek/gpueb.

* Require complete (ID, size) rows, 1..20 entries and exactly matching names.
* Validate IDs before any array access; reject duplicate/out-of-range IDs,
  duplicate/empty names, zero total size and overfull partitions. Names are
  indexed by ID, not the row order; zero-sized slots remain permitted.
* Bound the WHOLE physical range to the existing [0x40000000, 0x800000000)
  GPUEB window using subtraction, without base+size wraparound or BUG_ON.
* Reject a half-present address/size override; do not combine half a new DT
  range with stale global reservation data.
* Check allocations and ioremap failure, free every pre-publication allocation
  on failure, duplicate names for stable lifetime and publish the complete
  table/count with release/acquire ordering. Refuse a second initialization.
* Invalid numeric/name queries (including NULL names) safely return zero.

The pure layout validator used by this actual path is sanitizer-tested on the
host. The guarded kernel fixture compiles the actual parser/getters, uses the
real OF property API, fault-injects allocations and replaces ONLY mapping with
a bounded RAM allocation. Its test-only clear function is not a product
teardown implementation and has no live GPUEB/firmware clients.
The completed matrix passes 5083 assertions per insertion, three reloads,
covering 32 DT/fault cases, plus an unmarked-DT refusal before allocation.

Actual logger corrections
--------------------------

The genuine logger no longer returns a constant seven-byte placeholder. It reads
the shared1-MiB ring through I/O accessors, snapshots/validates geometry and both
cursors, uses private constant offsets, and returns only bytes copied to userspace.
Partial/failed user copies consume only accepted bytes. Exact-size mappings are
validated before any shared-memory writes. Layouts remain24-byte control plus
8-byte cursors; no shared field becomes a kernel pointer.

The four-word platform IPI message is fully initialized16-byte storage, honors
both enable and disable, propagates transport failure and publishes state only
after completion. This is not proof of firmware or physical IPI compatibility.
The marked fixture scripts IPI outcomes, not a substitute product provider.

Actual misc/sysfs registration is shared with the parent, with full failure
unwind and reverse-order devres withdrawal. Removal drains sysfs/IPI/readers and
poll work before retiring the mapping. Open descriptors carry generation IDs and
cannot consume a rebound device. Poll has a genuine cursor-check wake source
only while waiters exist, not an idle50-Hz timer.

Guarded VFS/sysfs/poll/devres tests pass114 callback assertions plus about65481
client assertions per insertion, three reloads and unmarked-DT refusal. They
exercise exact/wrapped/empty reads, both cursor bounds, corrupted geometry,
partial/failed user copies, asynchronous readiness/removal, IPI errors, disable,
stale descriptors, registration/action-allocation failures and a sleeping IPI
during removal. The actual logger fixture has55 matching kernel imports. The
parent integration separately compiles as an object, not a linked GPUEB module.
All memory is RAM and no coprocessor or real firmware is run.

Unresolved -- do not deploy this source
---------------------------------------

A numerical address window does NOT prove that the range is an actual owned
no-map reserved-memory region. Module-mode reservation lookup/ownership and
firmware boundaries still require verification. Successful mappings still
have the inherited module-lifetime ownership: the complete driver must first
stop all IPI/logger/timesync/raw-pointer clients before implementing unmapping.
This continuation deliberately does not introduce devm unmapping beneath live
clients or pretend the test-only cleanup is safe product removal.

The parent probe currently ignores reserved-memory/IPI init errors. Reorder and
repair its complete failure/remove path before any real binding. IPI table
counts, mailbox/pin/slot bounds, bitfields, IRQ ownership and partial registration
still need porting. Logger safety is now tested separately; the earlier memory
fixture still does not cover logger or mailbox behavior. Actual IPI ownership,
power/firmware shutdown and physical coherency, gpufreq/secure-bus protocol,
timesync/hw-voter/GHPM callbacks all remain gates. No complete GPUEB module
build, actual reserved region, firmware execution or hardware probe is claimed.
