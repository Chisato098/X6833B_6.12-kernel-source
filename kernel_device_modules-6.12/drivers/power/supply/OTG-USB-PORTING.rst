X6833B OTG and USB ownership candidates
=======================================

tran_otg.c and usb_switch.c are experimental 6.12 drivers, not 5.10 private
structure overlays. They require transsion,experimental-port and real suppliers
and calibrated properties. They are selected only by the isolated batch, not
production Kbuild/DT or a recovery stage.

OTG implements the six supplied stock export names, including the exact
tran_get_otg_hight_temp_flag spelling. Temperature/hysteresis uses the gauge's
tenths of Celsius without truncating a negative boundary to zero. Voltage,
current, source role, charger presence and protection limits are checked before
boost; notifier faults and periodic monitoring enter the same off path. Failed
enables attempt every relevant off operation. An uncertain stop retains the
charging exclusion. Releasing an exclusion never enables ordinary charging.
Shutdown blocks new operations and attempts the common off path, without
depending on devres removal happening during reboot.
The e-marker classifier uses four actual IIO_VOLTAGE processed samples in mV,
not a fabricated cable class. Factory file descriptors contain generations,
not devm pointers that could survive removal/rebind.

USB/RFC and both fast-charge algorithms share exclusive generation-tagged
leases. OTG must obtain the same connector ownership, not an independent source
permission. RFC bus callbacks retain their bus_lock -> usb_lock ordering;
withdrawal first prevents new leases, then drains the RFC owner/notifier/work.
Stale tokens cannot address a new mux instance. Ordinary USB role/DCP and each
owner's target/current bounds are checked. Unknown/high VBUS or failed cleanup
latches a fault instead of reporting a restored normal route.

The real main charger/controller must register tran_usb_guard. It owns hardware
AND software OVP, calibrated JEITA/PCB/bypass policy, source/sink arbitration and
bounded cleanup. No such physical guardian is implemented by these candidates.
The actual framework's checked OVP repair now validates MT6357 identity/bitmask,
checks uncached readback and propagates failures before relaxing software OVP.
The supplied MT6366 remains unsupported, not a successful protection operation.
Grouped RAM tests cover that actual path, but do not supply a guardian. See
CHARGER-OVP-PORTING.rst; do not infer physical high-voltage permission from it.
Missing guardian or real mux/supplier always refuses operation. Registration
alone is not permission, and no constant-success guardian is supplied. In
particular, loading the module on QEMU does not exercise pin routing or boost.

Batch-v16 compiles both candidates. Combined-v4 loads all 17 candidates and the
actual MMC bridge/support providers (37 modules, 1857 verified imports). Its
guarded class fixture passes 117 checks per reload, three reloads: real adapter
and algorithm class callbacks, concurrent unregister drain, retained-reference
refusal, single guardian registration and absent-mux/OTG rejection. Both RAM
fixtures refuse unmarked DT. These are NOT full USB/OTG probe/negotiation/fault
tests and do not prove physical controller/charger protection or calibration.

Still required: real main-controller ownership integration, board pin/IIO/source
contracts, complete stock factory/PSY/adapter behavior, probed supplier fault and
PM/removal tests, and physical VBUS/current/temperature validation. E3.1, rollback
and production module staging remain unchanged; no flash ZIP follows from these
compilation and virtual load tests.
