Remaining17 build-first workflow
================================

The owner's current request is to build the17 candidates first, then test them
together and fix failures individually. ``build-remaining-batch.py`` does only
the compilation step. It does not load modules, modify a phone stage, rebuild a
kernel, change protection settings, create a flash package or upload a release.

Run through the lab tool wrapper with a NEW output label, for example::

  ./tool python3 "$SRC/x6833b/build-remaining-batch.py" recovery-remaining17-build-v10 \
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

The new charge/factory candidates add two implementations to the earlier
batch-v7 inventory of10. Fingerprint-v2 is still reference-only, not an
equivalent stock port. Aging now has a typed experimental charge/gauge source,
not validated physical battery-ID/counter integration; expanded-key lacks
production DT/runtime validation; RFC/PCA lack real factory/USB/authentication
integration. This batch
uses the explicit stable generator mode and a private operation SRCU domain in
the support adapter class; all17 adapter export CRCs match the baseline.
No compiled candidate is promoted to a finished port or eligible for automatic
staging merely by these results. The five explicitly missing implementations
are MMC AutoK, HVDCP20, TC30, OTG and USB switch. The HVDCP20/TC30 voltage
transaction components are not relabelled as complete algorithm modules.

The candidate-provider graph is checked for missing nodes/cycles BEFORE any
build. Its topological layers include all transitive candidate providers;
failed providers block consumers explicitly rather than searching old outputs.
This extends the prior BSP/support-provider CRC checks; no stale dependency is
silently substituted. Host graph/arithmetic tests are not kernel runtime tests.

The baseline Image/configuration/symbol-version hashes are checked unchanged.
The existing E3.1 image pair and rollback package remain untouched. Combined
runtime/integration tests and any flash package are later, separate gates.
