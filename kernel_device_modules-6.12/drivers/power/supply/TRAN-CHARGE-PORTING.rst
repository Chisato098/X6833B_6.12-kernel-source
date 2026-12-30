X6833B charge-policy candidate -- not a deployed stock port
=========================================================

``tran_chg.c`` is an experimental 6.12 policy/accounting implementation. It
preserves the nine stock export names, but uses new typed request structures,
not the stock 5.10 ``mtk_charger`` offsets. All consumers must be adapted and
built together. Export-name equality is NOT binary or behavioral equivalence.
It is only selected by the isolated remaining17 batch, not production targets,
the recovery stage or E3.1. No physical charging experiment is authorized here.

Inputs and implemented behavior
-------------------------------

Probe requires ``transsion,experimental-port`` plus the complete seven-band
JEITA current/input/topoff data and all three PCB reduction curves. Missing
properties fail; no board-specific calibration is guessed. The consumer named
``pcb-temp`` must be a genuine IIO_TEMP channel whose processed values are
milli-Celsius. The consumer reference protects supplier withdrawal; a thermal
zone's raw name-lookup pointer is not cached. Positive IIO processed-result
formats are accepted, unlike unexpected positive PSY/charger error statuses.

Current limits clamp the caller's input/charge/CV requests, never increase them
to the PCB floor, and retain the session's maximum PCB reduction until unplug.
The below-zero PCB comparison remains signed. Factory limits and OTG can only
restrict the request. Real primary-charger operations implement capacity holds
and factory-stop/OTG exclusion. Missing sensors and failed enabling attempt
disable plus high-impedance recovery; errors are not converted into success.
Clearing a stop/OTG flag does not automatically enable charging. Full ownership
by the real charger/algorithm controller is still a mandatory integration gate.
The typed snapshot now also retains temperature_decicelsius. Capacity safety
and the new fast-charge consumers use it, so e.g. -0.1 C cannot become an
apparently permissible zero through integer truncation. The integer-Celsius
field remains for existing informational consumers.

The aging source reads real battery/charger PSY measurements and a dedicated
``plug-times`` NVMEM cell. That cell must be independently established as
exclusively owned, writable counter storage, never a fuse/calibration region.
No such cell is added to the production DT. The four-byte little-endian counter
uses absolute pending targets, exact write-byte counts and readback before
publication/retry. Short/error/delivered-but-reported-failed writes do not
silently lose an observed edge or count it twice. Corrupt/outside-writer values
refuse writes; signed overflow is rejected. Initial online state is not counted
as a new edge. This polling implementation does not guarantee observing brief
plug/unplug transitions between samples.

The actual stock aging-mode setup reads ``tran_aging_mode=1`` in /chosen
bootargs (stock .text 0x16b0). The adaptation checks a whole unique token in a
bounded NUL-terminated property, not a quoted substring or arbitrary boolean
function argument. Missing token means normal mode; malformed data is an error.
The stock additional-time value is zero-initialized .bss and has no producer in
the inspected module; this candidate does not invent a time-estimation formula.

Probe only publishes usable policy after its aging source and devres cleanup
are installed. Cleanup withdraws it, drains work/aging callbacks, and attempts
charger-off if controls were attempted, before releasing supplier references.
The aging callback lock order is aging -> policy; policy never calls back into
aging while holding its own lock.

Evidence and remaining gates
-----------------------------

The matching-kernel batch compiles this actual driver and its aging provider
with Android stable symbol-version generation. Host ASan/UBSan tests exercise
the same PCB/bootarg/counter code used by the driver. These are NOT kernel
runtime, physical NVMEM, JEITA enforcement or board calibration evidence.

Still required: review every stock request/consumer and thermal/topoff/bypass
branch, adapt the actual main charger/algorithm call sites, prove battery/gauge
units and battery-ID selection, establish real counter ownership, event-driven
plug accounting, supplier/control error and suspend/removal tests together
with the other candidates, and physical current/voltage/temperature validation.
No port status is promoted and no flash package follows from compilation.

V908 gauge integration
----------------------

The isolated build-gauge-candidate.sh retains the LBAT service and adds
CHARGE_COUNTER and CHARGE_FULL_DESIGN on mtk-gauge. The policy requires
both. The battery manager's capacity estimate cannot measure discharge.
The gauge reads the latched MT6358 CAR under ops_lock and uses the battery ID
to select tran-q-diff. The power supply values are in uAh; the V908 estimator
requires CAR in 0.1 mAh and Qmax in mAh. The stock PLUG_TIMES_show at 0x854
calls saletoll_get_addtion_time; the new getter reports the committed plug
count and propagates pending/errors. Actual V908 persistence is unconfirmed.
The RAM aging test exercises the real estimator and controls without probing
the PMIC. Physical calibration, gauge removal and supplier lifetime remain open.
