X6833B factory-interface candidate -- incomplete stock semantics
===============================================================

``tran_auto_test.c`` implements a guarded 6.12 factory PSY/sysfs interface and
the four stock export names. The 52 names/indices are taken from the supplied
stock module's ``tran_sysfs_field_tbl``; they are not vendor PSY property IDs.
It is not selected by production targets or any recovery stage. Probe requires
``transsion,experimental-port`` and real battery/charger/primary/PD suppliers.

Available measurements come from genuine PSY/charger/policy calls. New typed
values retain 6.12 units (uA/uV, temperatures C, gauge data 0.1mAh); remaining
stock unit/enumeration translations must be reviewed before compatibility is
claimed. Unsupported fields return EOPNOTSUPP, not fabricated sensor data.
In particular real_soc is not silently aliased to the UI capacity property.
The PSY only exposes the standard ONLINE/STATUS properties. It does not pretend
that the stock private-property namespace exists in the new kernel.

The input-current clamp and stop request use the actual policy controller.
Clearing a stop does not enable hardware. Fixed-type, quick-back and run-path
controls currently retain bounded policy requests, NOT evidence of actual
adapter detection, negotiated voltage or USB-mux ownership. Those consumers
are still missing. IRQ testing, proprietary algorithm measurements, factory
function dispatch and full stock get/set semantics remain unimplemented.

The driver receives real PD adapter attach/reset/detach notifications, but the
initial connection snapshot and complete TCPC/charger/PSY notifier integration
remain gates. It needs the separately built drained adapter-class candidate
for later runtime tests; the original BSP provider is not silently replaced.

Singleton reservation precedes sysfs/PSY publication; callbacks reject requests
until probe is ready or after withdrawal. Sysfs commands address their own
device, never a replacement singleton. Failed publication withdraws the owner;
remove drains sysfs and unregisters the notifier before supplier release.
Compilation is not proof of those concurrent runtime paths. In accordance with
the owner's build-first workflow, no new per-module QEMU run was started.

The row remains unresolved. Together with the other remaining17 candidates it
still needs real consumer/ABI work and combined supplier/fault/lifetime tests
before a phone test package may be assembled or uploaded.
