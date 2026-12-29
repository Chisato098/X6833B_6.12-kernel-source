X6833B RFC adapter wrapper candidate -- integration gates remain
================================================================

``pca_rfc_ta.c`` implements a real adapter-class wrapper over prop_ta_class,
not RS4's RFC wire protocol. Evidence: owner's pca_rfc_ta.ko SHA256
2646509f43c3588b6762d5ed0a7bb58ed0ab9f5937f8b6055394b5c791fe7ec7.

The reviewed stock callbacks cover status/temperature, setting and measuring
voltage/current, firmware, capability validation, CC state, watchdog and RFC
reset. CC is status bit0; OCP bit20; OTP bits17/18; OVP bit16. Stock RFC reset
disables watchdog then requests5300mV/3000mA; it is not a TCPC reset packet.
Both attempts are retained, with errors propagated instead of ignored.

The candidate uses the real PD adapter's detach/hard-reset notifier, which is
already fed by TCPC, instead of duplicating raw TCPC numeric event/configuration
assumptions. Detach clears the hard-reset count; five hard resets refuse normal
operations. Epoch checks prevent pre-detach measurements/capabilities from
being published as current. Watchdog disable/reset remain recovery operations.

Capability publication requires successful provider authentication, firmware,
range/power/duration reads and request-range checks. A missing operation is an
error. There is no old manufacturer-string authentication shortcut or invented
success. Since the new V908 RFC candidate deliberately does not fake stock's
no-op authentication, this is an outstanding real integration gate. All setting
requests still require the RFC driver's actual bus/protection owner.

Only the stock ``richtek,pca_rfc_ta`` node with the explicit experimental marker
can bind. adapter_name and all four numerical step/gap properties are required
and checked; capability flags retain their named stock DT properties. Firmware
is available through the real read-only ta_firmware attribute because the 6.12
adapter class has no stock get_ta_fw slot. No foreign adapter_ops layout is used.

The supplied stock code reads USB-switch private byte376 and invokes factory
property51. Neither is copied into a different 6.12 structure/enum. Actual
factory reporting and the full USB-switch/RFC ownership handshake remain
unimplemented. This is a compiled candidate, NOT proof of the complete stock
adapter/factory contract or permission for physical high-voltage use.

Adapter class prerequisite
---------------------------

The previous adapter class fetched callbacks without a lifetime read lock and
did not wait for sleeping operations at unregister. The accompanying candidate
adapter_class.c now uses a private operation SRCU domain, clears ops before
draining, initializes public/private driver data before publication, balances
device-add failures through put_device, and releases notifier/lockdep state at
final object release. The notifier domain remains separate so an operation can
unregister a notifier without waiting on its own operation read lock. Public
layouts/prototypes are unchanged.

The batch builds this support provider separately. Main candidates still link
against the pinned baseline's genuine CRCs; compare all replacement export
CRCs before a later combined run. Merely linking to the old provider does NOT
validate the new removal behavior. No baseline binary is overwritten or
automatically replaced. Provider callback/removal/notification faults and
combined tests remain required before any integration promotion.

Batch-v7 builds the wrapper with237 matching closure imports and the separate
adapter provider with28. All17 provider export CRCs match the unchanged BSP.
The generator selection explicitly retains Android --stable mode; a bare
command-variable override had lost that suffix, producing nonmatching exports.
No CRC or rule was patched to obtain this match. Current source/output and
baseline hashes pass readback. No new kernel runtime tests were started.
