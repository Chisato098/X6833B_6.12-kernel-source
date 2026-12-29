X6833B HVDCP20/TC30 continuation -- not deployable algorithms
===========================================================

``tran_fastcharge_voltage.c`` implements only the voltage transaction shared
by the two unresolved stock algorithms. It is NOT a replacement named
mtk_tran_hvdcp20.ko or mtk_tran_tc30.ko, does not register an algorithm/platform
driver, and is absent from production Makefile/Kleaf targets. It is explicitly
held from Android/recovery staging, even as a dependency provider.

Contract established from owner-supplied V908 modules
----------------------------------------------------

* Both stock modules register through chg_alg_device_register, not the newer
  tchg_alg_device_register API. Both include single/series charger settings,
  PCB current policy and smart_charging bypass status/energy queries.
* The stock HVDCP20 probe stores 5000000/9000000 uV, and TC30 stores
  5000000/7500000 uV (paired fields at offsets 0xb8/0xbc in these particular
  5.10 binaries). These offsets are evidence, NEVER a 6.12 struct overlay.
* HVDCP20 requests DP0.6, primary DP3.0 enable, then DM0.6. TC30 enables its
  primary GPIO. Each settles for 250 ms before VBUS verification. A series
  secondary charger is disabled first. Request tolerance is strictly <1 V.
* HVDCP20 recovery uses the DPDM provider's recover operation, then deasserts
  primary DP3.0 when a separate DPDM provider is present. TC30 deasserts its
  GPIO. The new component also waits and verifies 5 V, preserving every failed
  reset result instead of treating an attempted reset as success.

The pinned GPL Transsion reference is
ramabondanp/alps-kernel_device_modules at
701c96fc85841ce37b66dade93104088e3b037e5, drivers/power/supply/transsion.
Its tc_hvdcp20/tc_tc30 algorithms/HAL use a different tchg framework, tc_charger
and usb_control property tables, and do not supply the stock PCB-current/series
policy merely by renaming structs. Their property IDs must not be transplanted
into the current minimal tran_common_class enumeration.

New transaction guarantees
--------------------------

Calls use the actual hardened 6.12 charger_class/charger_transsion providers.
The component owns explicit device references, serializes requests and requires
a non-optional owner policy callback before/between/after negotiation steps.
The owner must hold policy/USB ownership and establish DCP presence, JEITA/PCB/
battery/current/bypass eligibility and BOTH hardware/software OVP for the
requested target. Missing policy is an initialization error. No fake provider,
hard-coded vendor property number, charging animation or constant sensor data
is supplied by this component.

It does not disable OVP, alter CV/current/MIVR limits, enable charging or
automatically re-enable the secondary. Those remain the real policy owner's
responsibility. There is no such completed owner in this continuation.

Negative and unexpected positive supplier statuses are errors. ADC arithmetic
does not cast arbitrary u32 values to signed integers or use overflowing abs().
The starting adapter must be near 5 V. An uncertain write engages recovery;
failure after any step triggers all required cleanup operations. Failed
recovery leaves the component engaged, refuses another negotiation and attempts
to disable primary and secondary charging. The original request error, cleanup
error and emergency-disable error remain distinct.

Atomic cancellation invalidates queued/in-flight requests and wakes the settle
wait. It cannot forcibly interrupt a supplier callback: the provider must
implement its own bounded cancellation/unbind contract. exit() blocks new
requests, drains the active request, attempts recovery and releases references.
The caller must stop new users and retain its policy data until exit returns.

Evidence and outstanding gates
-------------------------------

The isolated component builds against the matching 6.12 kernel with the genuine
charger_class provider: 51 matching imported-symbol CRCs in the closure. The
guarded fixture compiles this actual source, registers RAM-only charger devices
through the real class, and exercises both protocols/four provider topologies,
supplier/policy errors, cancellation, failed resets and provider unregister.
No physical charger or USB controller is registered by the fixture.
The latest complete matrix passes 4574 assertions per insertion, three reloads,
plus an unmarked-DT refusal before provider registration. Tests also check the
exact forward/reset call order, correct provider routing, initial non-5V refusal
and full-u32 ADC/tolerance boundaries. These are RAM provider tests, NOT proof
that a physical adapter or the board's protection policy is safe.

Still required: actual stock algorithm state machines and class publication/
teardown, complete DT settings, JEITA/PCB/series current/CV/6-pin behavior,
Huawei timer behavior, real smart_charging bypass/USB ownership contracts,
MIVR/OVP transitions, adapter selection, fault/unplug/replug integration and
physical current/voltage/thermal measurements. The two stock rows remain
UNRESOLVED; a working transaction component is not two finished module ports.
