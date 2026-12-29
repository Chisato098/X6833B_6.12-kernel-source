X6833B typed AutoK candidate for 6.12
====================================

This is an experimental implementation, not the old 5.10 msdc_host/result ABI.
The 18 stock export NAMES are retained with explicitly typed 6.12 interfaces;
all consumers must be rebuilt. No private offsets, CRC overrides or successful
placeholder measurements are used. Production Kbuild/DT/staging is unchanged.

Reference and implementation
-----------------------------

The comparison GPL reference is MiCode/Xiaomi_Kernel_OpenSource, commit
56ec519f688b624acf71a2dc3b81dd29dd23664b, drivers/mmc/host/mtk-mmc-autok.[ch].
Reference C/header SHA256:
7edbf285597de5e4ec9a50b0fb5c1d4a11a0bcd09d06db6898907a1383a45320 /
2877009c4a68f815074860b0111352abdbf2d978a8aac57f27a868c8f0465969.
Those sources and the supplied V908 exports inform the contract, not an alternate
msdc_host overlay. The new implementation uses owned providers and real MMC host
claims. Removal withdraws the provider and drains its active callback before
provider data can be freed; queued callers subsequently fail.

Bounded repeated command/data/DS scans collect pass masks for SDR104, HS200 and
HS400. Selection takes the centre of the widest LINEAR interval, not an invented
wraparound eye. Final combined taps are tested again. Results are published only
on success. Delivered-but-reported-failed writes roll back from a full snapshot;
failed rollback quarantines the provider. Per-vcore collection restores both
the old voltage and taps, invalidates failed recollections and requires all four
levels before merging their intersections. A one-tap eye is observable but NOT
evidence of adequate physical margin.

Actual 6.12 driver bridge
-------------------------

mtk-mmc-autok-provider.h is included in mtk-mmc.c ONLY with
X6833B_AUTOK_CANDIDATE. The device additionally requires
transsion,experimental-autok and transsion,autok-trials (1..40). No production
node is enabled. The bridge is built as a separate mtk-mmc.ko test provider.
It uses the real delay helpers/register definitions, runtime power/clocks,
bounded busy polling and CQE exclusion. It preserves the core's doing_retune
state so diagnostic requests do not recursively enter tuning. No direct
global-vcore regulator write is supplied: DVFS requests fail EOPNOTSUPP until
the platform DVFS owner is integrated.

Initial card tuning precedes mmc->card publication. SDR104/HS200 command scans
therefore use CMD19/21's separate command error, preserving pre-issue errors;
HS400 receives the core-owned card explicitly. Data mismatch/CRC/timeout at a
scanned tap invalidates that tap, not a successful result. Removal and missing
card/context remain distinct failures. This path has compiled and loaded, but
its physical commands/register rollback are NOT validated by the RAM fixture.

Evidence and remaining gates
-----------------------------

Batch-v16 builds all 17 candidates. fixtures-v2 builds the actual MMC bridge
with 633 matching imported-symbol CRCs in its provider closure. Combined-v4
loads it alongside the other candidates in a 37-module closure. The actual
AutoK exports pass 333 RAM-provider checks on each of three reloads; unmarked
DT is refused. These tests cover scans, mode dispatch, vcore intersections,
96 delivered write failures, rollback quarantine and provider withdrawal.

Still required: real MMC bridge fault/removal/CQE/power tests, complete stock
mode/tuning policy comparison, calibrated physical eye margins and a coordinated
DVFS owner. Existing storage/provider images and the E3.1 rollback pair remain
untouched. This is not a completed stock port or permission to flash it.
