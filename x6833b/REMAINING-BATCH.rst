Remaining17 build-first workflow
================================

The owner's current request is to build the17 candidates first, then test them
together and fix failures individually. ``build-remaining-batch.py`` does only
the compilation step. It does not load modules, modify a phone stage, rebuild a
kernel, change protection settings, create a flash package or upload a release.

Run through the lab tool wrapper with a NEW output label, for example::

  ./tool python3 "$SRC/x6833b/build-remaining-batch.py" recovery-remaining17-build-v18 \
    --workers 2 --jobs 2 --gendwarfksyms \
    "$LAB/work/matching-host-tools-v2/gendwarfksyms"

The prepared kernel, BSP providers and pinned LLVM/kernel-build-tools must
already be present. The coordinator delegates to build-recovery-local.py,
which checks the genuine imported-symbol CRC closure, including support
providers. There is no modpost-error bypass or symbol/vermagic patching.
The actual vendor SiP header supplies GPUEB's secure-call ID before the upstream
header sharing its include guard; no secure call is disabled or invented.

The selected matching gendwarfksyms runs in Android ``--stable`` mode, retaining
the existing kernel kABI rules. Replacing the whole Kbuild command variable
without its mode suffix produces different export CRCs despite unchanged public
headers. Direct calculation on the actual adapter object with the correct mode
matches all17 baseline exports. No CRC is overwritten and no new kABI hiding
rule is added. The builder records the generator hash/mode and full make argv.

Every one of the17 names in REMAINING-PORTS.rst receives a result row. Missing
implementations remain explicit failures, not renamed components or empty
modules. The script exits nonzero until all17 compile. ``result.json`` records
sources, output/log hashes, provider build receipts, references and outstanding
integration. The owner's pinned stock aging module is needed solely to extract
its numerical calibration table into that new output directory.

Current batch-v18 compiles all17 candidate rows, with zero build/dependency
failures, compiler/link warnings or missing-source rows. Three support builds
also pass, without the reference-only scheduler shim. Five earlier new
implementations provide typed MMC AutoK, separate HVDCP20/TC30 algorithms,
OTG and exclusive USB/RFC connector ownership. The algorithms register real
settings/state/monitor/reset operations, not two renamed voltage helpers.
The batch now uses tran_stock's actual V908 fingerprint control/identification
candidate, not common-v2, spi-mt65xx private structures or rs4_tee_sched. Its
unsupported Silead secure-client paths still fail explicitly; this change is
NOT a complete fingerprint HAL/TEE port or a finished17-port release.
Compilation has not closed stock-policy, supplier, calibration or lifetime
gates documented in REMAINING-PORTS.rst and the individual porting notes.

The candidate-provider graph is checked for missing nodes/cycles BEFORE any
build. Its topological layers include all transitive candidate providers;
failed providers block consumers explicitly rather than searching old outputs.
This extends the prior BSP/support-provider CRC checks; no stale dependency is
silently substituted. Host graph/arithmetic tests are not kernel runtime tests.

Combined tests (not physical validation)
----------------------------------------

After the full batch, build the guarded fixtures and the actual experimental
MMC-driver bridge, then run them together in a diskless guest::

  ./tool python3 "$SRC/x6833b/tests/remaining17-build-tests.py" \
    work/recovery-remaining17-fixtures-v4 work/recovery-remaining17-build-v18
  ./tool python3 "$SRC/x6833b/tests/stock-fingerprint-build-tests.py" \
    work/recovery-stock-fingerprint-v3
  ./tool python3 "$SRC/x6833b/tests/remaining17-build-ovp.py" \
    work/recovery-main-charger-ovp-v4
  ./tool python3 "$SRC/x6833b/tests/remaining17-run.py" \
    recovery-remaining17-fingerprint-ovp-v5 work/recovery-remaining17-build-v18 \
    work/recovery-remaining17-fixtures-v4/autok/remaining17-autok-test.ko \
    --class-fixture work/recovery-remaining17-fixtures-v4/classes/remaining17-class-test.ko \
    --mmc-provider work/recovery-remaining17-fixtures-v4/mmc-provider/mtk-mmc.ko \
    --fingerprint-fixture work/recovery-stock-fingerprint-v3/fixture/stock-fingerprint-fixture.ko \
    --fingerprint-client work/recovery-stock-fingerprint-v3/stock-fingerprint-io \
    --charger-framework-candidate work/recovery-main-charger-ovp-v4/framework/mtk_charger_framework.ko \
    --ovp-fixture work/recovery-main-charger-ovp-v4/fixture/remaining17-ovp-fixture.ko \
    --focus-fingerprint

Use fresh labels/outputs on a subsequent run. The focused fingerprint/OVP-v5 run
passes with all17 candidates in a37-module closure, the actual MMC bridge and
main framework, and2084 matching imported-symbol CRCs including fixtures.
The actual fingerprint driver passes2132 userspace checks and the actual OVP
path/framework export31 RAM checks. All four fixtures refuse unmarked DT.
Full dmesg is checked even when printk=3 hides warnings; parsing removes only
terminal color escapes and preserves the raw log hash.154 host tests pass.
The earlier unchanged AutoK API tests passed333 checks x3, and adapter/algorithm
callback/unregister tests117 x3. --focus-fingerprint keeps the complete closure
but does not repeat those completed API loops. Omit it for a deliberate full run.
The fingerprint helper's fixture/client are used here; the selected driver is
the batch's tran_fp.ko, not the helper's earlier standalone candidate.
The phone's actual mux, battery, GPIO, MMC/card or chargers are not exercised.

The builder's ordinary --provider still rejects ambiguous replacements.
--provider-override is an EXPLICIT disposable-test option requiring every
original exported name/CRC/GPL/namespace and vermagic to match; it records the
replacement hash and never edits the baseline. The two changed class providers
each retain all17 baseline export CRCs. Only the test closure selects them.

The real main charger/controller guardian, full charging/bypass policy,
coordinated MMC DVFS owner, remaining driver lifecycle/physical tests and the
complete fingerprint HAL/TEE contract still prevent a finished17-port release.
The actual framework OVP repair now refuses the unsupported MT6366 field, checks
hardware readback and propagates errors; it does not register a guardian or
grant high-voltage permission. See CHARGER-OVP-PORTING.rst and fingerprint's
tran_stock/STOCK-PORTING.rst for the exact remaining gates.
All17 unresolved/15held staging rows remain guarded. The baseline Image,
configuration and symbol-version hashes, E3.1 image pair, rollback and phone
staging remain unchanged. No flash package or GoFile upload follows from these
build/load/RAM tests; readiness is a separate gate, not an ignored failure.
