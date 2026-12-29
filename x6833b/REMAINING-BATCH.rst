Remaining17 build-first workflow
================================

The owner's current request is to build the17 candidates first, then test them
together and fix failures individually. ``build-remaining-batch.py`` does only
the compilation step. It does not load modules, modify a phone stage, rebuild a
kernel, change protection settings, create a flash package or upload a release.

Run through the lab tool wrapper with a NEW output label, for example::

  ./tool python3 "$SRC/x6833b/build-remaining-batch.py" recovery-remaining17-build-v16 \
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

Current batch-v16 compiles all17 candidate rows, with zero build/dependency
failures and no missing-source row. Four support builds also pass. Five new
implementations provide typed MMC AutoK, separate HVDCP20/TC30 algorithms,
OTG and exclusive USB/RFC connector ownership. The algorithms register real
settings/state/monitor/reset operations, not two renamed voltage helpers.
Fingerprint-v2 is STILL reference-only, not an equivalent stock port.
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
    work/recovery-remaining17-fixtures-v2 work/recovery-remaining17-build-v16
  ./tool python3 "$SRC/x6833b/tests/remaining17-run.py" \
    recovery-remaining17-combined-v4 work/recovery-remaining17-build-v16 \
    work/recovery-remaining17-fixtures-v2/autok/remaining17-autok-test.ko \
    --class-fixture work/recovery-remaining17-fixtures-v2/classes/remaining17-class-test.ko \
    --mmc-provider work/recovery-remaining17-fixtures-v2/mmc-provider/mtk-mmc.ko

Use fresh labels/outputs on a subsequent run. Current combined-v4 passes with
all17 candidates present in a37-module closure, including the experimental
MMC bridge and1857 matching imported-symbol CRCs. Actual AutoK API/RAM-provider
tests pass333 checks on each of three reloads; actual adapter/algorithm callback
and unregister tests pass117 on each reload. Both fixtures refuse unmarked DT.
The phone's actual mux, battery, GPIO, MMC/card or chargers are not exercised.

The builder's ordinary --provider still rejects ambiguous replacements.
--provider-override is an EXPLICIT disposable-test option requiring every
original exported name/CRC/GPL/namespace and vermagic to match; it records the
replacement hash and never edits the baseline. The two changed class providers
each retain all17 baseline export CRCs. Only the test closure selects them.

The real main charger/controller guardian, full charging/bypass policy,
coordinated MMC DVFS owner, remaining driver lifecycle/physical tests and the
reference-only fingerprint contract still prevent a finished17-port release.
All17 unresolved/15held staging rows remain guarded. The baseline Image,
configuration and symbol-version hashes, E3.1 image pair, rollback and phone
staging remain unchanged. No flash package or GoFile upload follows from these
build/load/RAM tests; readiness is a separate gate, not an ignored failure.
