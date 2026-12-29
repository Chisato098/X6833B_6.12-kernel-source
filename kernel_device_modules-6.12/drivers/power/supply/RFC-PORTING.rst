X6833B V908 RFC protocol candidate -- not a validated charging stack
==================================================================

``rfc_ta.c`` is a new source implementation based on the supplied V908 binary,
not a rename of rs4_rfc_ta.c. Stock SHA256:
469aec401288ca51ad7fd0f2b6b1731d517aba9ca51c60cf6a6e8ff43a132760.
It registers the actual prop_ta operations and uses genuine charger-class bridge
operations and I2C, with no fabricated reads or successful authentication.

Reviewed stock wire/register contract
-------------------------------------

* .text+0x1ff8 read: send[register,CRC8], wait800us, read[data...,CRC8].
* .text+0x23b8 write: send[register,length,data...,CRC8]. Both use CRC8 MSB
  polynomial0x07, initial0, and bracket a packet with primary_dvchg's real
  charger_dev_i2c_trans operation. These checksums detect transfer errors; they
  do not establish adapter identity or authenticate it.
* a0/a1/a3 contain4-byte version/firmware/date data; a2 contains8 manufacturer
  bytes. a4 is a little-endian16-bit power value divided by10. a5/a6 pair the
  maximum/minimum voltage(low16) and current(high16); a7 pairs measured output.
* a8 is32-bit status, with output-control support at bit29. a9 contains the two
  unsigned temperature bytes. b0 controls output, b1 is mode with watchdog bit1,
  b2 pairs voltage/current settings, b3 is the16-bit watchdog timeout.
* .text+0x2780 reads/modifies/writes/verifies b2. Mode, watchdog and paired
  settings also use readback/retry. Duration derives from a8 bits12..15 in
  minutes, or the stock25/33/45/120/180W duration table/default.

Safety and outstanding integration
----------------------------------

The old can_communicate path reads charger ONLINE and adapter_control property14
(``close TA output``), not a generic permission to drive the USB wires. Its
5.10 property IDs/private structures are not overlaid onto the 6.12 classes.
The new typed tran_rfc_bus_owner must grant an exclusive transaction lease,
enforce factory/USB/protection policy and restore normal USB on release. There
is currently no completed real owner; absence returns-ENODEV, not permission.
Its unregister drains the entire operation, and module/device references cover
callbacks. Voltage/current targets reach this owner before any setting I/O.

Only a new ``transsion,x6833b-rfc-ta`` I2C node with the explicit experimental
marker may bind. Probe never grabs or changes the stock global SDA/SCL pinctrl
states. Actual pin ownership belongs to the lease owner, not a probe side effect.
The charger supply and primary_dvchg handles are referenced and released.

All I2C lengths must match exactly; a bad CRC/short I/O cannot publish data.
Every attempted bridge enable gets a checked disable. Failed cleanup is
reported/latches uncertainty; no new packet may run until disable recovery
succeeds. Suspended/shutdown devices return errors, not the stock false success.
Requests outside representable register ranges are rejected instead of masked.

The stock authentication function at.text+0x1b48 only logs/returns0. This
candidate deliberately leaves that operation unsupported rather than claim a
successful authentication without evidence. No challenge, identity check or
security decision is bypassed. This remains an explicit integration gate.

Combined tests must cover packet encoding, bridge errors, CRC/short transfers,
lease denial/release failures, unplug/suspend/removal, readback, real factory/USB
ownership and adapter limits. No physical packet or high-voltage negotiation
has been performed. It is not selected by production Makefile/Kleaf/staging.

Batch-v7 compiles this actual source with81 matching imported CRCs in its
genuine provider closure, with Android stable symbol generation enabled. Source,
output and baseline hashes were independently read back. This is compile-only
evidence, not a claim that the owner/authentication/integration gates are done.
