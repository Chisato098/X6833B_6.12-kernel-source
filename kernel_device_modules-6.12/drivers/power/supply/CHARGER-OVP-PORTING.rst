Checked main-charger OVP path -- still not the connector guardian
===============================================================

The actual mtk_charger_framework source had two independently unsafe assumptions:

* pmic_set_register_value took (mask, shift), but disable_hw_ovp passed (11, 1)
  instead of (1, 11). The resulting mask was 0x16, not the intended bit 0x800.
  regmap failures were discarded and the caller still returned success.
* Address 0xb88 / bit11 is evidenced by the supplied MT6357 register definitions
  (MT6357_CHR_CON0 / MT6357_RG_VCDT_HV_EN), not a generic MT63xx layout. The
  supplied X6833B base DT names MT6366. It is not permission to write this field.

The corrected path matches both the PMIC compatible and actual MFD chip ID to
MT6357 before accessing its typed regmap. All unsupported PMICs, including
MT6366, return EOPNOTSUPP without I/O. Device/OF references are balanced,
PMIC withdrawal is serialized and a checked runtime-PM reference is held for
the operation. The correct bit is updated, and readback bypasses regcache.
An uncertain disable attempts to re-arm protection without hiding the original
error. Software's relaxed threshold is published only after hardware success.

The real mtk_chg_enable_vbus_ovp export now propagates failures, balances the PSY
reference and no longer caches a driver-data pointer. chr_get_debug_level had
its own cached pointer/leaked reference: the grouped withdrawal test exposed
the leak as a PSY unregister warning; that path now balances its lookup too.
Both original framework exports retain their original CRC/GPL/namespace records.

This is a protection correctness repair, NOT an MT6366 implementation and NOT
a tran_usb_guard provider. The real controller must still own connector leases,
calibrated JEITA/PCB/bypass/current policy, ordinary USB and source/sink exclusion.
Legacy algorithm HAL callers that ignore mtk_chg_enable_vbus_ovp errors, arbitrary
sw_ovp_threshold writes, the framework thread/remove lifetime and complete policy
serialization remain gates. No existing unsafe call is treated as permission to
negotiate a physical high voltage. The production BSP/stage is not replaced.

remaining17-build-ovp.py builds the genuine five-source framework and a separately
guarded RAM fixture containing the actual mtk_charger_intf.c, not a rewritten
protection mock. The fixture calls both that implementation and the actual
framework export using owned RAM PMIC/regmap/PSY suppliers. Its31 checks cover
correct mask/unrelated bits, chip/DT mismatch, transfer failure, readback mismatch,
cache-only updates, unchanged software thresholds on errors and PSY withdrawal.
The fixture refuses unmarked or non-QEMU DT before any resource registration.
The header's262163 ASan/UBSan checks cover the full16-bit register space and
positive/negative status, missing callback and ignored-write errors.

These tests run with all17 candidates, real MMC bridge and selected support
providers loaded together; full dmesg is checked even when printk=3 hides a WARN
from the console. Android toybox color escapes are removed only for parsing;
the complete raw log hash is retained. This is not real PMIC/protection voltage,
calibration or physical charging evidence, and does not authorize packaging.
