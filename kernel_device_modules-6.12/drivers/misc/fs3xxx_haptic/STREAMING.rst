FS3001 proc/mmap transport contract
==================================

This is an isolated developing driver, not a phone-loadable release. The
``fs3xxx_haptic`` staging guard remains mandatory. No firmware or motor waveform
is included in this implementation or in its RAM-only tests.

Established interface
----------------------

* Keep ``/proc/tiktap_buf`` and its one-byte start / two-byte stop doorbells.
  The byte values are not numeric commands. Other write lengths return EINVAL;
  an unreadable command returns EFAULT.
* Map exactly 16384 bytes at offset zero, shared and read/write. The fixed arm64
  layout is sixteen 1024-byte slots. Each has status at offset 0, an informational
  bit at 1, signed 16-bit length at 2, two reserved 64-bit fields at 4 and 12,
  register at 20 and a 1000-byte payload at 21. Native userspace pointer size
  cannot change this layout. The final three bytes are alignment padding.
* Status values remain VALID=0x55, FINISHED=0xaa and INVALID=0xff. Start invalidates
  all statuses and waits at most 100 ms for the first published VALID slot.
  Userspace must finish writing the length, register and payload before publishing
  VALID with release ordering, and wait for FINISHED with acquire ordering before
  reusing that slot. A consumed or invalid next slot ends the current stream;
  continuous producers must republish it before the consumer wraps around.
* Only lengths 1..1000 and the established RTP data register 0x30 are accepted.
  Traversal uses a private bounded index, NEVER either reserved shared field or
  the informational bit. Initial mappings contain no kernel addresses. Values
  supplied in the reserved fields are never dereferenced or returned as pointers.
* Snapshot each accepted length once and copy its payload to private storage
  before starting that frame. Neither a later shared length/register change nor
  a pointer value can control a kernel copy, clear size or I2C destination.
  Clear only the validated consumed payload, then length, then publish FINISHED.
* Split real I2C transfers according to both the validated SRAM/FIFO geometry
  and the adapter's max_write_len, including the address byte. A successful bulk
  helper returns zero; short, negative, start, poll and cleanup errors remain
  failures. Only bytes actually accepted by I2C are counted. FIFO stalls time
  out after 800 ms without progress; cancellation wakes the wait immediately.

Ownership and removal
----------------------

Streaming claims the device after draining active sleepable sysfs/LED/firmware
callers through the per-device interface semaphore. A short producer spinlock
also excludes atomic FF queueing during that claim. Then stop old producers,
cancel timers, drain work and threaded IRQ activity, and stop the old hardware
mode before queueing streaming work. The worker serializes hardware and RTP
access and owns its own QoS/wakeup request until cleanup. A failed cleanup
invalidates RAM readiness; restart requires the genuine validated RAM loader.

Every published hardware sysfs read/write is gated, including diagnostics and
firmware reload. FF upload/playback/erase and LED requests report EBUSY while
streaming owns the device; FF gain/IRQ/timer work cannot inject another producer.
FF playback and gain callbacks never wait for a timer or take a sleeping lock
under the input event spinlock. Playback generations invalidate old timers.

Removal marks the device stopping, wakes cancellation, removes and drains proc
callbacks, cancels the worker, detaches its hardware owner and drops the driver's
ring reference. Each open proc file and each VMA owns a separate ring reference;
VMAs also pin the module, including forked and split mappings. Existing mappings
therefore retain their dedicated pages after hardware removal without retaining
or touching freed device state. Old proc file operations and new mappings are
refused by procfs after removal. The ring is freed only after its final reference.
Mappings cannot be expanded, made executable or included in a core dump.

The stock ioctl reference only logged arbitrary requests and returned success;
there is no implemented ioctl command to reconstruct. Unknown ioctls deliberately
return ENOTTY instead of false success. A read-only diagnostic text snapshot
(``result=<errno> bytes=<count> active=<0|1>``) is additive, not a stock ioctl ABI.

Validation boundary
--------------------

``x6833b/tests/fs3001-stream-io.c`` uses real proc, mmap, I2C, input, LED, IRQ,
QoS, fork, VMA and module APIs in a marked diskless guest. Suppliers contain only
inert RAM and address-test patterns. These tests do not establish stock firmware,
calibration, RTP-file playback, physical motor behavior or full stock equivalence.
See PORTING.rst and x6833b/REMAINING-PORTS.rst for the still-open module gates.
