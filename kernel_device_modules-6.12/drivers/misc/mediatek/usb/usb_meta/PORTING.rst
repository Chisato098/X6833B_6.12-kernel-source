USB META lifecycle development -- NOT an automatic recovery service
===================================================================

This is the existing MediaTek GPL USB META implementation, adapted against the
matching X6833B 6.12 kernel. It is not the ordinary ADB/configfs gadget and must
not take ownership of that gadget during normal recovery boot.

Lifecycle corrections
---------------------

* Normal/inactive probes allocate no factory state. Remove uses this platform
  device's own driver data and does not unregister an uninitialized gadget.
* Only one complete, unique usbconfig=1 or usbconfig=2 bootloader token activates
  META. Substrings, suffixes, duplicate/conflicting and malformed tokens stay
  inactive. The /chosen reference is released on every path.
* Resolve the UDC phandle, platform device and readiness before class/sysfs
  publication. Missing suppliers defer without dereferencing NULL or leaking a
  device reference. Retain the actual supplier device until teardown completes.
* Register once through usb_composite_probe(), without the inherited temporary
  composite bootstrap or copying/rewriting internal gadget-driver callbacks.
  Reject binding outside the referenced controller's device ancestry. Never
  detach an existing gadget owner, and synchronously unregister any successful
  registration that did not bind. Serialize the singleton tables and unwind
  only successful registrations. This requires the matching 6.12 composite
  Android notification implementation, expressed as a Kconfig dependency.
* Start the deferrable monitor only after successful enable. Stop and synchronously
  drain it, composite notification work and META uevent work before freeing their
  objects. Composite notification work is initialized per composite object and
  forwards to the real META worker; the old global one-time/no-op workaround is
  removed. A previous gadget's work must never outlive its composite object.
* Unregister exact child/root device pointers rather than searching by dev_t=0.
  Only initialized functions are cleaned; partial ACM/mass-storage allocations
  and descriptor failures unwind. Propagate mass-storage/config/connect errors.
* Retain the stock mediatek,usb_meta DT alias alongside mediatek,usb-meta.
  Implement the stock 2048-byte append/space/wrap log interface per device,
  bounding every 255-byte chunk and never inheriting the signed-char length
  overflow. The ASan/UBSan test covers non-NUL input, full-page writes and wrap.
* Reject invalid enable writes without leaking the mutex. Reject duplicate
  function-list entries instead of corrupting a list. Preserve ACM port selection
  across disable/re-enable and remove only successfully bound ports on error.

Validation and remaining gates
-------------------------------

The isolated standalone meta.ko compiles against the unchanged matching v3b
kernel with 74 matching imported-symbol CRCs. The factory-mode parser is tested
under ASan/UBSan. x6833b/tests/usb-meta-test.c compiles the actual driver callbacks
into a guarded disposable fixture; it is not a replacement implementation. It
uses the unmodified kernel dummy_hcd software provider, not physical USB, disks,
OEM services or synthetic authentication responses. Standalone module loading
is a separate, passive check and does not establish a successful hardware probe.

The newest port matrix passes 112 assertions in inactive mode and 241 in each
factory mode, three fixture loads each (1782 lifecycle assertions). Factory tests wait for
the dummy host's actual configuration, execute the monitor, disable/re-enable,
and unload with notification work active. The script crosses the three-second
monitor deadline after unload. A separate unmarked-DT run proves early refusal.
An existing ACM gadget remains bound when a competing META probe returns EBUSY.
The additional guarded userspace client transfers exact binary payloads of
1..16384 bytes in both directions through real CDC-ACM/g_serial TTYs. Factory
mode 2 also exercises WRITE10, SYNCHRONIZE_CACHE and READ10 through the actual
USB SCSI mass-storage stack and a RAM-only backing file. It verifies both
ttyGS0 and ttyGS3, and repeats I/O after host disconnect/re-enumeration. The
unchanged original signed CDC-ACM from the matching bundle supplies the host
side: an unsigned external rebuild is correctly rejected by GKI restrictions.
No kernel protection or signature was modified. The first prior-owner fixture
missed its string table and panicked in composite teardown; the fixed fixture
and native-TLS userspace client pass the complete matrix. Failed runs remain
separate evidence, not passing results.

Keep both the fixture and dummy_hcd out of every product stage and phone image.
The fixture refuses an unmarked/non-QEMU tree before any side effects. The
factory bootargs in its diskless guest are test inputs, not phone properties.

The stock meta.ko has no exports. Its DT alias and log interface are now present,
based on its pinned contract and the GPL meta.c reference at MiCode revision
b183d9cceaeb4329781b597e4b520ea6a2687c7a. Physical controller/ADB ownership,
supplier hot-removal, suspend and the complete factory-host protocol still need
review/validation. Do not claim full stock equivalence from dummy USB tests.
The stock row remains UNRESOLVED; both meta and its former usb_meta candidate
name are held from automatic Android/recovery staging, including dependencies.
