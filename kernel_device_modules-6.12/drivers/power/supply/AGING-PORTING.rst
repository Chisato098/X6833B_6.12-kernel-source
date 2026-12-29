X6833B battery aging candidate -- charger/gauge integration still required
========================================================================

``tran_battery_aging.c`` implements the stock coulomb-delta/temperature/SOC
estimator, five sysfs controls and battery_fg_aging export, with 6.12 device
ownership and a typed snapshot interface instead of dereferencing the old
charger's private structure. It is not in production Makefile/Kleaf targets.

Evidence is the owner's tran_battery_aging.ko, SHA256
bddb23f62db6fb76882d35c4127013213d36c06adc48f17133a14dd473b21640.
The inspected functions begin at .text+0x158 (estimator), +0x668 (probe),
+0x920 (reset) and +0xcf8 (calculate). The 6x500 integer battery_aging_list
is extracted from that exact hash by x6833b/extract-aging-table.py into a
new build directory. No executable code, firmware or stock module is copied
into the candidate; the generated numerical header is not checked into Git.

Five descending calibrated rows and the sixth zero-filled stock row are
preserved in the generated data. Probe refuses the zero row as a calibration.
The stock battery_aging_module0..3 properties select rows; aging_bat_id must
currently be supplied explicitly, rather than guessing a gauge's battery ID.

Deliberate safety differences: reject the stock calculate[500] out-of-bounds
case, bound inverse lookup across repeated entries, reject negative/overflowed
results and invalidate fuel-gauge continuity after supplier loss. Uevent errors
are reported; no fabricated qmax, plug count or measurement is returned when
the real source is missing. Snapshot callbacks are serialized with unregister.

Batch-v4 compiled the actual module against the unchanged 6.12 BSP with 20
matching imported CRCs. This is compile evidence, not runtime or hardware
validation. The real charger/gauge source, battery-ID integration, estimator
fault/concurrency tests, Android permissions and combined-module tests remain
required. A compiled candidate must not be reported as a completed stock port.
