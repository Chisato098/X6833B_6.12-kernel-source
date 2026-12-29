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

Actual IPI table corrections
-----------------------------

The actual ``gpueb_ipi_table_init`` now returns errno and validates the complete
OF input before publishing tables or reaching mailbox hardware. Require scalar
properties with exactly one cell, 1..16 mailboxes, 1..2^20 slots, four-byte slots
and a timesync mailbox strictly below the mailbox count. Require whole rows,
equal nonzero send/receive counts <=20 and exactly matching, nonempty, unique
names within each direction. Channel IDs must form a unique permutation of the
registered channel range; the common IPI core indexes its arrays with these IDs.

Validate full-width mailbox/option cells BEFORE assigning bitfields. Accumulate
send and then receive offsets in DT row order with subtraction-based capacity
checks, before any offset assignment. Oversized message sums are errors, not
debug messages after truncation. Copy names, unwind all partial allocations,
publish a complete table with release/acquire ordering and serialize/reject
repeat initialization. Name lookups reject NULL and distinguish absent/unready
tables without dereferencing unpublished pointers.

The marked ``gpueb-ipi-table-test.c`` compiles this actual source against the
real mailbox/IPI ABI headers, uses actual OF properties and faultable RAM
allocations, and REFUSES any supplier invocation during parser tests.
The initial QEMU matrix passes 125 DT/fault vectors, 13905 checks per insertion,
three reloads plus an unmarked-DT guard. All 43 table/name allocation failure points
unwind, and concurrent initialization permits exactly one winner. The fixture
has 33 matching kernel imports. This is parser evidence, NOT mailbox activation,
timesync correctness, full IPI registration/unwind or physical firmware evidence.
Its cleanup is test-only with no registered clients. Reproduction runner:
``x6833b/tests/gpueb-ipi-table-run.py``.

IPI call-wrapper corrections
-----------------------------

``mtk_ipi_send_compl_to_gpueb`` now rejects unpublished/unregistered channel
tables, invalid signed IDs/options/lengths, missing send/receive pins and absent
receive buffers before acquiring power or entering the common core. Preserve the
common-core ``len == 0`` full-message convention. Refuse WAIT calls in atomic or
IRQ-disabled context instead of reaching the common core's BUG path; POLLING
retains its atomic calling convention.

After a successful power acquire, always attempt release even when send/ACK
fails. Retain the first send error if cleanup also fails, and return the release
error when sending succeeded. The wrapper does not invent successful hardware
results or assume that a failed acquire can safely be balanced: partial-acquire
recovery and the real GHPM provider's ownership are still outstanding gates.

The extended v2 fixture scripts power/send outcomes ONLY in its wrapper tests.
It covers both options, malformed requests, context refusal, zero/full message
lengths, positive and negative provider errors, and exact acquire/send/release
order. No common IPI-core registration or physical power operation occurs. The
completed matrix passes 16991 checks per insertion, three reloads and the guard;
the fixture has 37 matching imports. After a server restart, exact-source and
raw-log readback recovered this completed result without rerunning the matrix.

Timesync layout and callback lifetime
--------------------------------------

``gpueb_timesync_init(pdev)`` now checks the actual timer pin, its mailbox and
four-word extent against the probed mailbox mapping before creating workers or
writing a word. Invalid/missing names, slot sizes, offsets, mailbox indices,
disabled/unmapped mailboxes and allocation/action failures are returned as
errors. An existing owner rejects another initialization.

A statically initialized spinlock protects the atomic update export even before
probe and after release. Device-managed cleanup disables publication, cancels the
timer, drains work and destroys the queue before older parent devres mappings can
be reclaimed. Suspend drains queued updates before publishing freeze; resume
reinitializes the timecounter and restarts updates. The mutable cyclecounter is
not placed in read-only-after-init storage, since reprobe/resume must modify it.

The marked ``gpueb-timesync-test.c`` uses actual timer/work/devres APIs and RAM
mailbox writes. It passes 106 checks per insertion, three reloads, plus an
unmarked-DT refusal; the fixture has 46 matching imports. It covers invalid layout,
allocation failures, real deferred refresh, freeze/resume, unbind/rebind and an
atomic updater racing teardown. Parent and timesync also compile as Kbuild
objects with symbol-version generation retained. On the migrated host this
object check uses ``KCFLAGS=-gz=zlib``: its system libdw cannot read Zstd-compressed
DWARF. This changes debug compression only, not the kernel configuration, CFI or
symbol-version enforcement. It is NOT a full GPUEB link, mailbox-write fault
test, firmware protocol test or proof of parent/common-core removal safety.

The byte-length continuation passes ``sizeof(u32)`` to the mailbox writer, not
one byte. The default provider happened to round that byte up to a word, hiding
the bug; a byte-exact copy callback would truncate it. The updated fixture invokes
the matching, unmodified ``mtk-mbox.ko`` on RAM with both copy paths. It verifies
all payload bytes, version/header order, sentinel words and provider counters.
The completed matrix passes 117 checks x3 plus the guard; provider and fixture
have 80 matching imports in their closure. Both parent/timesync Kbuild objects
also pass. This adds no mailbox probe, IRQ, physical mapping or firmware test.

Mailbox-write failure continuation
-----------------------------------

Each four-word update now stops at the first supplier failure. Negative errors
are preserved and positive non-success statuses become ``-EIO``. A failed or
possibly-delivered write cannot clear the pending snapshot: the unchanged void
update export retries from the first word with a new version. Direct updates and
the GHPM-deferred path use the same error-aware writer.

Initial write failure removes the devres action and drains all timesync state,
returning the supplier error instead of successful probe. Suspend/resume return
errors through the parent's PM callbacks. Failed freeze attempts an unfreeze and
restores active refresh because a rejected suspend may receive no resume call;
the first freeze error remains the result even if its undo also fails. Resume
reports a failed unfreeze while retaining the pending update and refresh source.

The extended RAM/provider matrix passes 339 checks per insertion x3 plus guard.
It injects failure at every word, negative/positive statuses, undelivered and
delivered-but-reported-failed writes, init cleanup/retry, direct/deferred updates,
and failed suspend/resume recovery. Successful writes still run the real matching
mailbox provider; injection is confined to the marked fixture. Parent/timesync
objects pass with the new PM return types. This does not validate firmware's
response to interrupted transactions or GHPM's real power/ownership protocol.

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
repair its complete failure/remove path before any real binding. Actual mailbox
resource extents, IRQ ownership, IPI-core partial registration and teardown still
need repair; table bounds do not fix these lifetimes. Logger safety is tested
separately; the earlier memory
fixture still does not cover logger or mailbox behavior. Actual IPI ownership,
power/firmware shutdown and physical coherency, gpufreq/secure-bus protocol,
timesync integration with real power/firmware, as well
as hw-voter/GHPM callbacks, remain gates. No complete GPUEB module
build, actual reserved region, firmware execution or hardware probe is claimed.
